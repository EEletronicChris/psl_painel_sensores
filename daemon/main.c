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
 
 /* ==========================================
 * FUNÇÃO EXECUTADA POR CADA THREAD
 * ========================================== */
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
    // Fazemos o cast, copiamos o descritor do socket e...
    int con = *(int *)arg;
    // ...liberamos a memória alocada pelo main para evitar vazamento de memória.
    free(arg);
    
    // Buffer persistente de acumulação: guarda bytes que chegaram do socket
    // mas ainda não formaram uma linha completa (sem '\n').
    char buf[MAX_LINHA];
    size_t usado = 0;   /* quantos bytes válidos há no buffer (início de buf) */

    for (;;) {
        // Lê do socket para o FINAL da região já usada do buffer.
        // Isso preserva os bytes da linha incompleta que ficaram da iteração anterior.
        // Se o buffer está cheio (usado == sizeof buf), não lê nada e sai para a checagem de linha longa.
        ssize_t r = read(con, buf + usado, sizeof buf - usado);
        
        if (r == 0)
            break;   /* EOF: o cliente fechou a conexão → termina a thread */
        
        if (r < 0) {
            if (errno == EINTR)
                continue;   /* read foi interrompido por sinal; tenta de novo */
            perror("read");
            break;          /* erro real (ex: conexão resetada) → encerra */
        }
        
        usado += (size_t)r;   /* agora há 'r' bytes novos válidos no buffer */

        // O socket é um fluxo: neste buffer pode haver 0, 1 ou várias linhas completas.
        // 'ini' aponta para o início da linha ainda não processada.
        char *ini = buf, *fim;
        
        // Procura '\n' dentro da região ainda válida (de 'ini' até buf+usado).
        // (usado - (ini - buf)) = quantos bytes válidos restam a partir de 'ini'.
        while ((fim = memchr(ini, '\n', usado - (size_t)(ini - buf))) != NULL) {
            *fim = '\0';   /* corta a string exatamente no '\n' */
            
            // Aceita também "\r\n" (clientes Windows): se o byte anterior é '\r',
            // também o zera, para que 'ini' seja uma linha "limpa".
            if (fim > ini && fim[-1] == '\r')
                fim[-1] = '\0';
            
            // Gera a resposta específica do comando desta linha.
            char resp[MAX_LINHA];
            // sizeof resp - 1 reserva espaço para o '\n' que será concatenado abaixo.
            trata_comando(ini, resp, sizeof resp - 1);
            
            strcat(resp, "\n");   /* protocolo: toda resposta termina com '\n' */
            
            // Envia a resposta inteira. 'envia_tudo' é um wrapper que trata
            // escritas parciais (write pode escrever menos que o pedido).
            // ⚠️ Aqui deveria ser 'con', não 'fd' (provável bug de digitação).
            if (envia_tudo(con, resp, strlen(resp)) < 0)
                goto fim;   /* cliente sumiu (EPIPE/ECONNRESET) → encerra a thread */
            
            ini = fim + 1;   /* próxima linha começa logo após o '\n' processado */
        }
        
        // Chegou aqui: não há mais '\n' na região processada.
        // Os bytes restantes (de 'ini' até buf+usado) formam uma linha
        // INCOMPLETA que precisa ser preservada para o próximo read().
        //
        // 1) Desconta os bytes já processados (do início até 'ini').
        usado -= (size_t)(ini - buf);
        
        // 2) Move os bytes restantes para o início do buffer.
        //    Usamos memmove (e não memcpy) porque as regiões de origem e destino
        //    se sobrepõem — memcpy tem comportamento indefinido nesse caso.
        memmove(buf, ini, usado);
        
        // 3) Se o buffer encheu e ainda não há '\n', a linha é longa demais
        //    (o cliente está mandando uma mensagem gigante sem terminador).
        if (usado == sizeof buf) {
            const char *e = "ERRO 2 linha longa demais\n";
            envia_tudo(con, e, strlen(e));
            break;   /* encerra a conexão para não continuar consumindo recursos */
        }
    }
fim:
    // Sempre fecha o fd da conexão (o descritor é "propriedade" desta thread).
    // ⚠️ Aqui também deveria ser 'con', não 'fd'.
    close(con);
    return NULL;
}
