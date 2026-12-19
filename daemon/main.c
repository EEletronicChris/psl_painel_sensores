/* daemon/main.c -- daemon do projeto (socket Unix + threads de cliente)
 *
 * Cria o socket Unix, atende cada cliente numa thread, executa os comandos do
 * PROTOCOLO.md usando a API de sensors.h e encerra com SIGTERM (systemctl stop)
 * ou Ctrl+C. Teste com:  nc -U $XDG_RUNTIME_DIR/sensor_hub.sock
 *
 * Ainda falta (R1): esperar (join) as threads de cliente no encerramento.
 */
#define _GNU_SOURCE                      /* ppoll(), open_memstream() */

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "comandos.h"
#include "protocolo.h"
#include "sensors.h"

/* Argumento de cada thread de cliente: o fd E o contexto de sensores.
 * (sem o ctx a thread nao teria como chamar a API de sensors.h) */
typedef struct {
    int          fd;
    SensorsCtx  *sensors;
} ClienteArg;

/* =========================================================================
 * FLAG GLOBAL DE ENCERRAMENTO (SIGTERM e SIGINT)
 * ========================================================================= */
static volatile sig_atomic_t encerrar = 0;

static void evoque_handler(int sig) {
    (void)sig;
    encerrar = 1;                    /* so a flag: o laco principal faz o resto */
}

/* ==========================DECLARACAO DAS AUXILIARES======================== */
static int   ja_rodando(const struct sockaddr_un *end);
static int   envia_tudo(int fd, const char *buf, size_t n);
static void  recusa_cliente(int con, int codigo);
static int   processa_linha(int con, SensorsCtx *ctx, char *linha);
static void *atende_cliente(void *arg);

/* =========================================================================
 * MAIN
 * ========================================================================= */
int main(void) {
    /* ---- 1. Endereco do socket Unix ---- */
    struct sockaddr_un end = { .sun_family = AF_UNIX };
    caminho_socket(end.sun_path, sizeof(end.sun_path));

    /* ---- 2. Instancia unica ---- */
    if (ja_rodando(&end)) {
        fprintf(stderr, "sensorsd: ja existe um daemon em %s\n", end.sun_path);
        return 1;
    }
    unlink(end.sun_path);            /* limpa socket orfao de execucao anterior */

    /* ---- 3. Sinais ----
     * a) handler que so liga a flag (SEM SA_RESTART).
     * b) SIGTERM/SIGINT BLOQUEADOS em todas as threads.
     *    Um sinal dirigido ao processo pode ser entregue a QUALQUER thread que
     *    nao o bloqueie (inclusive a coletora ou uma de cliente). Se isso
     *    acontecer, a thread principal nunca acorda e o daemon nao encerra.
     *    Bloqueando ANTES de criar qualquer thread, todas herdam a mascara; so
     *    a principal a libera, e apenas dentro do ppoll() (ver laco abaixo). */
    struct sigaction sa = { .sa_handler = evoque_handler };
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);        /* cliente sumiu: write() devolve EPIPE */

    sigset_t bloqueados, originais;
    sigemptyset(&bloqueados);
    sigaddset(&bloqueados, SIGTERM);
    sigaddset(&bloqueados, SIGINT);
    pthread_sigmask(SIG_BLOCK, &bloqueados, &originais);

    /* ---- 4. Socket servidor ---- */
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) {
        perror("socket");
        return 1;
    }
    if (bind(srv, (struct sockaddr *)&end, sizeof end) < 0) {
        perror("bind");
        close(srv);
        return 1;
    }
    if (listen(srv, MAX_CLIENTS) < 0) {
        perror("listen");
        close(srv);
        unlink(end.sun_path);
        return 1;
    }
    fprintf(stderr, "sensorsd: escutando em %s\n", end.sun_path);

    /* ---- 5. Coleta de sensores (thread de trabalho) ---- */
    SensorsCtx *sensors = sensors_criar(SENSORS_INTERVALO_PADRAO_MS);
    if (!sensors || sensors_iniciar(sensors) != 0) {
        fprintf(stderr, "sensorsd: falha ao iniciar coleta de sensores\n");
        sensors_destruir(sensors);   /* aceita NULL */
        close(srv);
        unlink(end.sun_path);
        return 1;
    }

    /* ---- 6. Laco principal: aceita conexoes, uma thread por cliente ---- */
    struct pollfd pfd = { .fd = srv, .events = POLLIN };
    while (!encerrar) {
        /* ppoll troca a mascara por 'originais' (sinais liberados) SO durante a
         * espera e de forma atomica: um SIGTERM nao se perde entre o teste de
         * 'encerrar' e o bloqueio (diferente de testar a flag e chamar accept). */
        if (ppoll(&pfd, 1, NULL, &originais) < 0) {
            if (errno == EINTR)
                continue;            /* chegou sinal: o while testa a flag */
            perror("ppoll");
            break;
        }

        int con = accept(srv, NULL, NULL);
        if (con < 0) {
            if (errno != EINTR)
                perror("accept");
            continue;
        }

        ClienteArg *arg = malloc(sizeof *arg);
        if (arg == NULL) {
            recusa_cliente(con, ERRO_DAEMON_SOBRECARGADO);
            continue;
        }
        arg->fd = con;
        arg->sensors = sensors;

        /* UMA unica chamada: pthread_create devolve 0 ou o numero do erro. */
        pthread_t t;
        int rc = pthread_create(&t, NULL, atende_cliente, arg);
        if (rc != 0) {
            fprintf(stderr, "sensorsd: pthread_create: %s\n", strerror(rc));
            free(arg);
            recusa_cliente(con, rc == EAGAIN ? ERRO_DAEMON_SOBRECARGADO
                                             : ERRO_INTERNO);
            continue;
        }
        pthread_detach(t);           /* TODO (R1): guardar handles para join */
    }

    /* ---- 7. Encerramento ---- */
    fprintf(stderr, "sensorsd: encerrando\n");
    close(srv);
    unlink(end.sun_path);
    /* TODO (R1): antes de destruir, acordar e dar join nas threads de cliente.
     * Hoje uma thread ainda ativa pode chamar a API depois deste destruir. */
    sensors_destruir(sensors);
    return 0;
}

/* ============================FUNCOES AUXILIARES============================ */

/* Tenta conectar ao socket: se conectar, ja existe um daemon atendendo. */
static int ja_rodando(const struct sockaddr_un *end) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return 0;
    int ok = connect(fd, (const struct sockaddr *)end, sizeof *end) == 0;
    close(fd);
    return ok;
}

/* write() pode escrever MENOS do que o pedido: laco ate enviar tudo.
 * Retorna 0 em sucesso, -1 em erro real. */
static int envia_tudo(int fd, const char *buf, size_t n) {
    while (n > 0) {
        ssize_t w = write(fd, buf, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        buf += w;
        n -= (size_t)w;
    }
    return 0;
}

/* Responde um erro a um cliente que NAO vai ser atendido e fecha o fd. */
static void recusa_cliente(int con, int codigo) {
    char resp[MAX_LINHA];
    resposta_erro(resp, sizeof resp, codigo);     /* ja termina em '\n' */
    envia_tudo(con, resp, strlen(resp));
    close(con);
}

/* =========================================================================
 * EXECUTA UMA LINHA E ENVIA A RESPOSTA COMPLETA
 * -------------------------------------------------------------------------
 * LIST e ALL geram respostas de varias linhas, que nao cabem em um buffer
 * fixo de MAX_LINHA (512). O stream de memoria cresce sozinho: os handlers
 * so fazem fprintf, e a resposta inteira sai num unico envia_tudo().
 * Retorna 0 = continua, 1 = cliente pediu QUIT, -1 = erro de E/S.
 * ========================================================================= */
static int processa_linha(int con, SensorsCtx *ctx, char *linha) {
    char *resp = NULL;
    size_t len = 0;
    FILE *m = open_memstream(&resp, &len);

    if (m == NULL) {
        char e[MAX_LINHA];
        resposta_erro(e, sizeof e, ERRO_INTERNO);
        return envia_tudo(con, e, strlen(e)) < 0 ? -1 : 0;
    }

    int quit = trata_comando(ctx, linha, m);
    fclose(m);                       /* fecha e finaliza 'resp' e 'len' */

    int rc = 0;
    if (resp == NULL) {
        char e[MAX_LINHA];
        resposta_erro(e, sizeof e, ERRO_INTERNO);
        rc = envia_tudo(con, e, strlen(e));
    } else {
        rc = envia_tudo(con, resp, len);     /* len == 0 (linha vazia): no-op */
    }
    free(resp);
    return rc < 0 ? -1 : quit;
}

/* =========================================================================
 * THREAD QUE ATENDE UM CLIENTE
 * -------------------------------------------------------------------------
 * O socket Unix e um FLUXO: acumulamos bytes num buffer e so processamos
 * quando ha um '\n' (linha completa).
 * ========================================================================= */
static void *atende_cliente(void *p) {
    ClienteArg a = *(ClienteArg *)p;     /* copia fd e ctx ... */
    free(p);                             /* ... e libera o argumento do heap */
    int con = a.fd;

    char buf[MAX_LINHA];
    size_t usado = 0;                    /* bytes validos no inicio de buf */
    int descartando = 0;                 /* 1 = ignorando o resto de uma linha longa */

    for (;;) {
        ssize_t r = read(con, buf + usado, sizeof(buf) - usado);
        if (r == 0)
            break;                       /* EOF: cliente fechou */
        if (r < 0) {
            if (errno == EINTR)
                continue;
            perror("read");
            break;
        }
        usado += (size_t)r;

        /* Estamos no meio de uma linha longa demais (ja respondemos 413):
         * joga fora tudo ate o proximo '\n' e retoma o fluxo normal depois. */
        if (descartando) {
            char *nl = memchr(buf, '\n', usado);
            if (nl == NULL) {            /* ainda nao terminou: descarta e le mais */
                usado = 0;
                continue;
            }
            usado -= (size_t)(nl + 1 - buf);
            memmove(buf, nl + 1, usado);
            descartando = 0;
        }

        char *ini = buf, *fim;
        while ((fim = memchr(ini, '\n', usado - (size_t)(ini - buf))) != NULL) {
            *fim = '\0';
            if (fim > ini && fim[-1] == '\r')    /* aceita "\r\n" */
                fim[-1] = '\0';

            int st = processa_linha(con, a.sensors, ini);
            if (st != 0)                 /* 1 = QUIT, -1 = cliente sumiu */
                goto sair;

            ini = fim + 1;
        }

        /* sobra de linha INCOMPLETA: move para o inicio (memmove: regioes
         * sobrepostas) e espera o proximo read() */
        usado -= (size_t)(ini - buf);
        memmove(buf, ini, usado);

        /* buffer cheio e sem '\n': linha longa demais. Responde 413 e passa a
         * descartar ate o fim dessa linha (PROTOCOLO.md, secao 6). Nao fechamos
         * a conexao: fechar com bytes nao lidos faz o kernel mandar RST e o
         * cliente pode nem receber o ERR. */
        if (usado == sizeof buf) {
            char e[MAX_LINHA];
            resposta_erro(e, sizeof e, ERRO_LINHA_MUITO_LONGA);
            if (envia_tudo(con, e, strlen(e)) < 0)
                break;
            usado = 0;
            descartando = 1;
        }
    }
sair:
    close(con);
    return NULL;
}