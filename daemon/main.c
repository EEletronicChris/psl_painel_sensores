/* daemon/main.c -- esqueleto do daemon do projeto
 *
 * O que ja funciona: cria o socket Unix, atende cada cliente numa thread,
 * responde PING e encerra de forma limpa com SIGTERM (systemctl stop) ou
 * Ctrl+C. Teste com:  nc -U $XDG_RUNTIME_DIR/projeto.sock
 *
 * O que falta (o projeto de voces): os comandos do PROTOCOLO.md, as threads
 * de trabalho com dados compartilhados (R2) e esperar as threads de cliente
 * no encerramento (R1).
 */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "../comum/protocolo.h"
#include "sensors.h"

/* =========================================================================
 * FLAG GLOBAL DE ENCERRAMENTO -> ativa tratamento do SIGTERM e SIGINT
 * -------------------------------------------------------------------------
 * sig_atomic_t garante que a leitura/escrita dessa variavel dentro de um
 * tratador de sinal seja atomica (sem risco de leitura parcial).
 * volatile impede que o compilador "cache" o valor num registrador,
 * forçando a releitura a cada acesso no while principal.
 * ========================================================================= */
static volatile sig_atomic_t encerrar = 0;

/* Tratador de sinal: NAO faz nada alem de ligar a flag para que o laço
 * principal trate SIGTERM e SIGINT
*/
static void evoque_handler(int sig) {
    (void)sig;                       /* parametro nao usado */
    encerrar = 1;                    /* so a flag: o laco principal faz o resto */
}

/* =========================================================================
 * TRATAMENTO DE COMANDO
 * -------------------------------------------------------------------------
 * Recebe uma linha JA sem o '\n' e preenche 'resp' com a resposta
 * (tambem sem '\n' -- quem adiciona o '\n' e o atende_cliente).
 * ========================================================================= */
static void trata_comando(const char *linha, char *resp, size_t tam) {
    if (strcmp(linha, "PING") == 0)
        snprintf(resp, tam, "OK PONG");
    /* TODO: os demais comandos do PROTOCOLO.md */
    else
        snprintf(resp, tam, "ERRO %d comando desconhecido", ERRO_COMANDO_DESCONHECIDO);
}

/* =========================================================================
 * ESCRITA COMPLETA NO SOCKET
 * -------------------------------------------------------------------------
 * write() pode escrever MENOS bytes do que foi pedido (escrita parcial).
 * Este laco garante que todos os 'n' bytes sejam efetivamente enviados.
 * Trata EINTR (sinal interrompeu a syscall) tentando de novo.
 * Retorna -1 em erro real, 0 em sucesso.
 * ========================================================================= */
static int envia_tudo(int fd, const char *buf, size_t n) {
    while (n > 0) {
        ssize_t w = write(fd, buf, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;            /* sinal: tenta de novo */
            return -1;               /* erro real */
        }
        buf += w;                    /* avança o ponteiro */
        n -= (size_t)w;              /* desconta o que ja foi enviado */
    }
    return 0;
}



/* =========================================================================
 * DEFINIÇÃO DE FUNÇÕES AUXILIARES
 * ========================================================================= */
static void *atende_cliente(void *arg);

static int ja_rodando(const struct sockaddr_un *end);

/* =========================================================================
 * MAIN
 * ========================================================================= */
int main(void) {
    /* ---- 1. Monta o endereco do socket Unix (familia + caminho) ---- */
    struct sockaddr_un end = { .sun_family = AF_UNIX };
    // Obtem o caminho do socket usando a função auxiliar definida em protocolo.h
    caminho_socket(end.sun_path, sizeof(end.sun_path)); 

    /* ---- 2. Testa se já não tem um servidor rodando nesse enedereço---- */
    if (ja_rodando(&end)) {
        fprintf(stderr, "sensorsd: ja existe um daemon em %s\n", end.sun_path);
        return 1;
    }
    /* Se não tem socket rodando, limpa lixo e abre um novo */
    unlink(end.sun_path);            

    /* ---- 3. Configura tratadores de sinal ---- 
     * SIGTERM: systemctl stop
     * SIGINT : Ctrl+C
     */
    struct sigaction sa = { .sa_handler = evoque_handler };
    // Sem SA_RESTART de proposito: assim o accept() é interrompido com EINTR 
    // e o laco principal consegue testar a flag 'encerrar'.
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    /* SIGPIPE: se o cliente sumir no meio de um write(), em vez de matar
     * o processo com SIGPIPE, queremos receber EPIPE e tratar como erro. */
    signal(SIGPIPE, SIG_IGN);

    /* ---- 4. Cria o socket servidor ---- */
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) {
        perror("socket");
        return 1;
    }
    if (bind(srv, (struct sockaddr *)&end, sizeof end) < 0) {
        perror("bind");
        return 1;
    }
    if (listen(srv, 8) < 0) {        /* fila de 8 conexoes pendentes */
        perror("listen");
        return 1;
    }
    fprintf(stderr, "sensorsd: escutando em %s\n", end.sun_path);


    //=======INICIO PARTE OBSCURA, PRECISA MELHOR ENTENDIMENTO========
    /* ---- 5. Inicia a coleta de sensores (thread de trabalho) ---- */
    SensorsCtx *sensors = sensors_criar(SENSORS_INTERVALO_PADRAO_MS);
    if (!sensors || sensors_iniciar(sensors) != 0) {
        fprintf(stderr, "sensorsd: falha ao iniciar coleta de sensores\n");
        sensors_destruir(sensors);
        close(srv);
        unlink(end.sun_path);
        return 1;
    }
    //=======FIM PARTE OBSCURA, PRECISA MELHOR ENTENDIMENTO========

    /* ---- 6. Laco principal: aceita conexoes e cria uma thread por cliente ---- */
    while (!encerrar) {
        int con = accept(srv, NULL, NULL);
        if (con < 0) {
            if (errno == EINTR)
                continue;            /* sinal: o while testa a flag */
            perror("accept");
            continue;                /* erro transitorio: tenta de novo */
        }
        /* Aloca o fd num int no heap para passar a thread (cada thread
         * recebe seu proprio ponteiro -- nao podemos passar &con porque
         * 'con' e reutilizado a cada iteracao). */
        int *arg = malloc(sizeof *arg);
        if (arg == NULL) {
            close(con);
            continue;
        }
        *arg = con;
        pthread_t t;
        if (pthread_create(&t, NULL, atende_cliente, arg) != 0) {
            fprintf(stderr, "sensorsd: pthread_create falhou\n");
            free(arg);
            close(con);
            continue;
        }
        /* detach: nao vamos dar join nessa thread agora. Ela se limpa
         * sozinha ao terminar. (TODO R1: guardar handles para join no fim.) */
        pthread_detach(t);
        /* TODO (R1): guardar as threads de cliente para espera-las no fim */
    }

    /* ---- 7. Encerramento limpo ---- */
    fprintf(stderr, "sensorsd: encerrando\n");
    close(srv);                      /* para de aceitar novas conexoes */
    unlink(end.sun_path);            /* remove o arquivo do socket do disco */
    return 0;
}

/* =========================================================================
 * FUNÇÕES AUXILIARES
 * ========================================================================= */

/* =========================================================================
 * VERIFICACAO DE INSTANCIA UNICA
 * -------------------------------------------------------------------------
 * Tenta conectar ao socket. Se conectar, ja existe um daemon atendendo
 * (nao vamos derrubar ele). Se falhar, o caminho esta livre.
 * Retorna 1 se ja existe daemon, 0 caso contrario.
 * ========================================================================= */
static int ja_rodando(const struct sockaddr_un *end) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return 0;
    int ok = connect(fd, (const struct sockaddr *)end, sizeof *end) == 0;
    close(fd);
    return ok;
}

/* =========================================================================
 * THREAD QUE ATENDE UM CLIENTE
 * -------------------------------------------------------------------------
 * Cada conexao aceita gera uma thread que roda esta funcao.
 * O socket Unix e um FLUXO (stream): os bytes podem chegar em pedacos
 * arbitrarios. Por isso acumulamos num buffer e so processamos quando
 * encontramos um '\n' (linha completa).
 * ========================================================================= */
static void *atende_cliente(void *arg) {
    int fd = *(int *)arg;
    free(arg);                       /* o int foi alocado no main: libera aqui */
    char buf[MAX_LINHA];
    size_t usado = 0;                /* quantos bytes validos ha no buffer */

    for (;;) {
        /* Le do socket para o final do buffer (nao sobrescreve o acumulado) */
        ssize_t r = read(fd, buf + usado, sizeof buf - usado);
        if (r == 0)
            break;                   /* o cliente fechou a conexao */
        if (r < 0) {
            if (errno == EINTR)
                continue;
            perror("read");
            break;
        }
        usado += (size_t)r;

        /* o socket e um fluxo: processa cada linha completa do buffer
         * (podem ter chegado varias linhas de uma vez, ou uma linha
         *  quebrada em varios read()) */
        char *ini = buf, *fim;
        while ((fim = memchr(ini, '\n', usado - (size_t)(ini - buf))) != NULL) {
            *fim = '\0';             /* fecha a string no '\n' */
            if (fim > ini && fim[-1] == '\r')
                fim[-1] = '\0';      /* aceita tambem "\r\n" (clientes Windows) */
            char resp[MAX_LINHA];
            /* sizeof resp - 1 reserva espaco para o '\n' que sera concatenado */
            trata_comando(ini, resp, sizeof resp - 1);
            strcat(resp, "\n");      /* protocolo: toda resposta termina com '\n' */
            if (envia_tudo(fd, resp, strlen(resp)) < 0)
                goto fim;            /* cliente sumiu: encerra a thread */
            ini = fim + 1;           /* proxima linha comeca apos o '\n' */
        }

        /* Move os bytes nao processados (linha incompleta) para o inicio */
        usado -= (size_t)(ini - buf);
        memmove(buf, ini, usado);

        /* Se o buffer encheu sem achar '\n', a linha e longa demais */
        if (usado == sizeof buf) {
            const char *e = "ERRO 2 linha longa demais\n";
            envia_tudo(fd, e, strlen(e));
            break;
        }
    }
fim:
    close(fd);                       /* sempre fecha o fd da conexao */
    return NULL;
}