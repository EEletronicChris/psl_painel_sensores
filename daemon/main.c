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

/* Verifica se o daemon ja esta em execucao. Recebe o endereco do socket */
static int   ja_rodando(const struct sockaddr_un *end);
/* Envia todos os bytes de um buffer para um descritor de arquivo */
static int   envia_tudo(int fd, const char *buf, size_t n);
/* Recusa uma conexao de cliente */
static void  recusa_cliente(int con, int codigo);
/* Processa uma linha de comando recebida de um cliente */
static int   processa_linha(int con, SensorsCtx *ctx, char *linha);

/*---------Thread que atende um cliente---------*/
static void *atende_cliente(void *arg);

/* =========================================================================
 * MAIN
 * ========================================================================= */
int main(void) {
    /* ---- 1. Monta o endereco do socket Unix (familia + caminho) ---- */
    struct sockaddr_un end = { .sun_family = AF_UNIX };
    // Obtem o caminho do socket usando a função auxiliar definida em protocolo.h
    caminho_socket(end.sun_path, sizeof(end.sun_path));

    /* ---- 2. Testa instancia unica ---- */
    if (ja_rodando(&end)) {
        fprintf(stderr, "sensorsd: ja existe um daemon em %s\n", end.sun_path);
        return 1;
    }
    unlink(end.sun_path);            /* limpa socket orfao de execucao anterior */

    /* ---- 3. Sinais ----
     * a) handler que so liga a flag (SEM SA_RESTART).
     */
    struct sigaction sa = { .sa_handler = evoque_handler };
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    /* SIGPIPE: se o cliente sumir no meio de um write(), em vez de matar
     * o processo com SIGPIPE, queremos receber EPIPE e tratar como erro. */
    signal(SIGPIPE, SIG_IGN);

    /* b) SIGTERM/SIGINT BLOQUEADOS em todas as threads.
     *    Um sinal dirigido ao processo pode ser entregue a QUALQUER thread que
     *    nao o bloqueie (inclusive a coletora ou uma de cliente). Se isso
     *    acontecer, a thread principal nunca acorda e o daemon nao encerra.
     *    Bloqueando ANTES de criar qualquer thread, todas herdam a mascara; so
     *    a principal a libera, e apenas dentro do ppoll() (ver laco abaixo).
     */
    sigset_t bloqueados, originais;
    sigemptyset(&bloqueados);
    sigaddset(&bloqueados, SIGTERM);
    sigaddset(&bloqueados, SIGINT);
    // bloqueia sinais para as threads filhas herdarem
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
    if (listen(srv, MAX_CLIENTS) < 0) { /* fila de 8 conexoes pendentes */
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
                perror("accept");   /* erro transitorio: tenta de novo */
            continue;               /* sinal: o while testa a flag */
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
        // rc: return code
        int rc = pthread_create(&t, NULL, atende_cliente, arg);
        if (rc != 0) {
            fprintf(stderr, "sensorhubd: pthread_create: %s\n", strerror(rc));
            free(arg);
            recusa_cliente(con, rc == EAGAIN ? ERRO_DAEMON_SOBRECARGADO
                                             : ERRO_INTERNO);
            continue;
        }
        pthread_detach(t);           /* TODO (R1): guardar handles para join */
    }

    /* ---- 7. Encerramento ---- */
    fprintf(stderr, "sensorhubd: encerrando\n");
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
 * Trata EINTR (sinal interrompeu a syscall) tentando de novo.
 * Retorna 0 em sucesso, -1 em erro real. */
static int envia_tudo(int fd, const char *buf, size_t n) {
    while (n > 0) {
        ssize_t w = write(fd, buf, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;           /* sinal: tenta de novo */
            return -1;              /* erro real */
        }
        buf += w;                   /* avança o ponteiro */
        n -= (size_t)w;             /* desconta o que ja foi enviado */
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
    /* cria um FILE* que escreve num buffer de memoria. O buffer cresce sozinho dinamicamente, 
     * enquanto que len é atualizado conforme os handlers escrevem, e a resposta inteira sai 
     * num unico envia_tudo().
     */
    FILE *m = open_memstream(&resp, &len);

    if (m == NULL) {
        char erro[MAX_LINHA];
        resposta_erro(erro, sizeof erro, ERRO_INTERNO);
        // Se -1, erro de E/S: cliente sumiu (EPIPE/ECONNRESET) → encerra a thread
        return envia_tudo(con, erro, strlen(erro)) < 0 ? -1 : 0;
    }

    // classifica e executa o comando, escrevendo a resposta no stream de memoria 'm'.
    int quit = trata_comando(ctx, linha, m);
    fclose(m);                       /* fecha e finaliza 'resp' e 'len' */

    int rc = 0;
    if (resp == NULL) {
        char erro[MAX_LINHA];
        resposta_erro(erro, sizeof erro, ERRO_INTERNO);
        rc = envia_tudo(con, erro, strlen(erro));
    } else {
        rc = envia_tudo(con, resp, len);     /* len == 0 (linha vazia): no-op */
    }
    free(resp);
    // retorna 1 = QUIT, -1 = cliente sumiu, 0 = continua
    return rc < 0 ? -1 : quit;
}

/* =========================================================================
 * THREAD QUE ATENDE UM CLIENTE -> ENQUADRAMENTO -> parsing -> resposta
 * -------------------------------------------------------------------------
 * O socket Unix e um FLUXO: acumulamos bytes num buffer e so processamos
 * quando ha um '\n' (linha completa).
 * ========================================================================= */
static void *atende_cliente(void *arg) {
    ClienteArg a = *(ClienteArg *)arg;     /* copia fd e ctx ... */
    free(arg);                             /* ... e libera o argumento do heap para main reciclar */
    int con = a.fd;

    /* Buffer persistente de acumulação: guarda bytes que chegaram do socket
     * mas ainda não formaram uma linha completa (sem '\n').
     */
    char buf[MAX_LINHA];
    size_t usado = 0;                    /* quantos bytes válidos há no buffer (início de buf) */
    int descartar = 0;                   /* flag descartar = 1, descarta o resto de uma linha longa */

    // laço externo: continua lendo do socket até o cliente fechar a conexão ou ocorrer erro.
    for (;;) {
        /* Lê do socket para a região ainda não usada do buffer.
         * Isso preserva os bytes da linha incompleta que ficaram da iteração anterior.
         * Se o buffer está cheio (usado == sizeof buf), não lê nada e sai para a checagem de linha longa.
         */
        ssize_t novos_bytes = read(con, buf + usado, sizeof(buf) - usado);

        // Caso o cliente feche a conexão, read() retorna 0 (EOF): encerra a thread.
        if (novos_bytes == 0)
            break;                       
        
        // Caso ocorra um erro de leitura.
        if (novos_bytes < 0) {
            if (errno == EINTR)
                continue;       /* read foi interrompido por sinal: tenta de novo */
            perror("read");
            break;              /* erro real (ex: conexão resetada): termina a thread */
        }

        usado += (size_t)novos_bytes; /* agora há 'novos_bytes' válidos no buffer */

        // Caso linha longa demais persistente(decartar = 1 e ja respondemos 413).
        if (descartar) {
            // procura o '\n' no buffer até 'usado' bytes. 
            char *primeira_ocorrencia = memchr(buf, '\n', usado);
            // Se nao achar, descarta tudo e le mais.
            if (primeira_ocorrencia == NULL) {
                usado = 0;
                continue;
            }

            // +1 para descartar o '\n'.
            primeira_ocorrencia+= 1;
            usado -= (size_t)(primeira_ocorrencia - buf);
            // Move o restante('usado' bytes) para o inicio do buffer.
            memmove(buf, primeira_ocorrencia, usado);
            descartar = 0;
        }

        /* O socket é um fluxo: neste buffer pode haver 0, 1 ou várias linhas completas.
         * 'ini' apontará para o início da linha ainda não processada.
         * 'fim' apontará para o '\n' encontrado.
         */
        char *ini = buf, *fim;

        // laço interno: processa todas as linhas completas encontradas no buffer.
        for (;;) {
        /*  Procura '\n' dentro da região ainda válida (de 'ini' até buf+usado).
         * ini - buf = bytes já lidos, então, (usado - (ini - buf)) = quantos bytes válidos 
         * restam a partir de 'ini'.
         */
            fim = memchr(ini, '\n', usado - (size_t)(ini - buf));
            if (fim == NULL)
                break;
            *fim = '\0';    /* corta a string exatamente no '\n' */

            // Aceita também "\r\n" (clientes Windows): se o byte anterior é '\r',
            // também o zera, para que 'ini' seja uma linha "limpa".
            if (fim > ini && fim[-1] == '\r')    /* aceita "\r\n" */
                fim[-1] = '\0';

            // Processa a linha completa e envia a resposta ao cliente.
            // Retorna 0 = continua, 1 = cliente pediu QUIT, -1 = erro de E/S.
            int situacao = processa_linha(con, a.sensors, ini);
            if (situacao != 0)                 /* 1 = QUIT, -1 = cliente sumiu */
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
            descartar = 1;
        }
    }
sair:
    close(con);
    return NULL;
}