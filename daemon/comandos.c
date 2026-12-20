/* daemon/comandos.c -- tratamento dos comandos do protocolo (lado servidor) */
#define _POSIX_C_SOURCE 200809L          /* strtok_r */

#include <errno.h>
#include <inttypes.h>                    /* PRId64 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "comandos.h"
#include "protocolo.h"

/* comando + 1 argumento + 1 "sobra": o token extra permite DETECTAR
 * argumentos demais (ex.: "GET a b"), em vez de ignora-los em silencio. */
#define MAX_TOKENS 3

/* Tipos de comando (so o servidor precisa disso) */
typedef enum {
    CMD_HELLO,
    CMD_LIST,
    CMD_ALL,
    CMD_GET,
    CMD_INTERVAL,
    CMD_QUIT,
    CMD_DESCONHECIDO
} cmd_t;

/* ---------- Tabela de erros ---------- */
typedef struct {
    int codigo;
    const char *msg;
} ErroProtocolo;

static const ErroProtocolo TABELA_ERROS[] = {
    {ERRO_COMANDO_DESCONHECIDO, "Comando desconhecido ou sintaxe inválida"},
    {ERRO_ID_NAO_ENCONTRADO,    "id de sensor inexistente"},
    {ERRO_LINHA_MUITO_LONGA,    "Linha maior que 512 bytes"},
    {ERRO_PARAMETRO_INVALIDO,   "Argumento fora do intervalo ou com formato inválido"},
    {ERRO_INTERNO,              "Erro interno do daemon"},
    {ERRO_DAEMON_SOBRECARGADO,  "Daemon sobrecarregado (limite de clientes) ou encerrando"},
};

/* =========================================================================
 * FORMATA ERRO  ("ERR <codigo> <mensagem>\n")
 * ========================================================================= */
void resposta_erro(char *resp, size_t tam, int codigo) {
    const char *m = "erro desconhecido";    /* fallback seguro */

    for (size_t i = 0; i < sizeof TABELA_ERROS / sizeof TABELA_ERROS[0]; i++) {
        if (TABELA_ERROS[i].codigo == codigo) {
            m = TABELA_ERROS[i].msg;
            break;
        }
    }
    snprintf(resp, tam, "ERR %d %s\n", codigo, m);
}

/* Versao que escreve direto no stream de resposta. */
static void escreve_erro(FILE *out, int codigo) {
    char buf[MAX_LINHA];
    resposta_erro(buf, sizeof buf, codigo);
    fputs(buf, out);
}

/* ---------- Auxiliares de parsing ---------- */

/* =========================================================================
 * TOKENIZACAO DE LINHA
 * -------------------------------------------------------------------------
 * Recebe uma linha e preenche o vetor tok com os 'tokens'(substrings), usando
 * como delimitadores os caracteres ' ' e '\t'. Retorna o numero de tokens encontrados.
 * A funcao strtok_r() é usada para permitir reentrancia e evitar problemas com
 * chamadas concorrentes em threads.
 * A funcao modifica a string original, substituindo os delimitadores por '\0'.
 * ========================================================================= */
static int tokeniza(char *linha, char *tok[], int max_tok) {
    int n = 0;
    // usar save como estado interno para strtok_r
    char *save = NULL;
    // retorna o primeiro token encontrado na linha, ou NULL se nao houver mais tokens
    char *p = strtok_r(linha, " \t", &save);

    while (p != NULL && n < max_tok) {
        tok[n++] = p;
        // pega o proximo token, usando NULL para continuar a partir da ultima chamada
        p = strtok_r(NULL, " \t", &save);
    }
    return n;
}

/* String -> long. Retorna 0 em sucesso, -1 se nao for um inteiro valido. */
static int parse_int(const char *s, long *out) {
    char *fim;
    errno = 0;
    long v = strtol(s, &fim, 10);
    if (errno != 0 || fim == s || *fim != '\0')
        return -1;
    *out = v;
    return 0;
}

/* =========================================================================
 * PARSE DE COMANDO PARA INTEIRO
 * -------------------------------------------------------------------------
 * Recebe uma string e retorna o comando correspondente (enum cmd_t).
 * ========================================================================= */
static cmd_t parse_cmd(const char *s) {
    if (strcmp(s, "HELLO") == 0)    return CMD_HELLO;
    if (strcmp(s, "LIST") == 0)     return CMD_LIST;
    if (strcmp(s, "ALL") == 0)      return CMD_ALL;
    if (strcmp(s, "GET") == 0)      return CMD_GET;
    if (strcmp(s, "INTERVAL") == 0) return CMD_INTERVAL;
    if (strcmp(s, "QUIT") == 0)     return CMD_QUIT;
    return CMD_DESCONHECIDO;         /* sem isto: retorno indefinido */
}

/* ---------- Um handler por comando ---------- */

/* LIST -> "OK <n>" + n linhas "SENSOR <id> <tipo> <unidade> <label...>" */
static void cmd_list(SensorsCtx *ctx, FILE *out) {
    SensorMeta *lista = NULL;
    size_t qtd = 0;

    if (sensors_listar(ctx, &lista, &qtd) < 0) {
        escreve_erro(out, ERRO_INTERNO);
        return;
    }
    fprintf(out, "OK %zu\n", qtd);
    for (size_t i = 0; i < qtd; i++) {
        fprintf(out, "SENSOR %s %s %s %s\n",
                lista[i].id, lista[i].tipo, lista[i].unidade, lista[i].label);
    }
    free(lista);                      /* o chamador libera (ver sensors.h) */
}

/* ALL -> "OK <n> <ts_ms>" + n linhas "VAL <id> <valor>" (mesmo snapshot) */
static void cmd_all(SensorsCtx *ctx, FILE *out) {
    SensorSnapshot snap;

    if (sensors_snapshot(ctx, &snap) < 0) {
        escreve_erro(out, ERRO_INTERNO);
        return;
    }

    fprintf(out, "OK %zu %" PRId64 "\n", snap.qtd, snap.ts_ms);
    for (size_t i = 0; i < snap.qtd; i++)
        fprintf(out, "VAL %s %s\n", snap.itens[i].id, snap.itens[i].valor_str);
    sensors_liberar_snapshot(&snap);
}

/* GET <id> -> "OK <id> <valor> <ts_ms>"   (o id e UMA STRING, ex.: bat.bat0.capacity) */
static void cmd_get(SensorsCtx *ctx, const char *id, FILE *out) {
    SensorLeitura leitura;
    int64_t ts_ms = 0;

    if (strlen(id) >= SENSORS_ID_MAX) {           /* nenhum id real e tao grande */
        escreve_erro(out, ERRO_ID_NAO_ENCONTRADO);
        return;
    }
    
    if (sensors_obter_um(ctx, id, &leitura, &ts_ms) < 0) {
        /* ENOENT = id nao existe (404). Qualquer outro errno e problema nosso (500) */
        escreve_erro(out, errno == ENOENT ? ERRO_ID_NAO_ENCONTRADO : ERRO_INTERNO);
        return;
    }
    fprintf(out, "OK %s %s %" PRId64 "\n", leitura.id, leitura.valor_str, ts_ms);
}

/* INTERVAL        -> "OK <ms atual>"
 * INTERVAL <ms>   -> altera o periodo de coleta e responde "OK <ms>" */
static void cmd_interval(SensorsCtx *ctx, const char *arg, FILE *out) {
    if (arg == NULL) {
        int atual = sensors_obter_intervalo(ctx);
        if (atual < 0)
            escreve_erro(out, ERRO_INTERNO);
        else
            fprintf(out, "OK %d\n", atual);
        return;
    }

    long ms;
    /* Checa o intervalo ANTES de converter para int (evita overflow no cast) */
    if (parse_int(arg, &ms) < 0 ||
        ms < SENSORS_INTERVALO_MIN_MS || ms > SENSORS_INTERVALO_MAX_MS) {
        escreve_erro(out, ERRO_PARAMETRO_INVALIDO);
        return;
    }
    if (sensors_definir_intervalo(ctx, (int)ms) < 0) {
        escreve_erro(out, errno == EINVAL ? ERRO_PARAMETRO_INVALIDO : ERRO_INTERNO);
        return;
    }
    fprintf(out, "OK %ld\n", ms);
}

/* =========================================================================
 * TRATAMENTO DE COMANDO
 * ========================================================================= */
int trata_comando(SensorsCtx *ctx, char *linha, FILE *out) {
    // Vetor de strings para armazenar os tokens(argumentos) da linha de comando.
    char *tok[MAX_TOKENS];
    int n = tokeniza(linha, tok, MAX_TOKENS); // número de tokens encontrados na linha

    if (n == 0)                       /* linha vazia: ignorada, sem resposta */
        return 0;

    // converte o primeiro token para enum cmd_t e decide ação em switch case,
    // parecido com máquina de estados.
    cmd_t comando = parse_cmd(tok[0]);
    switch (comando) {
    case CMD_HELLO:
        if (n != 1) { 
            escreve_erro(out, ERRO_COMANDO_DESCONHECIDO); 
            return 0; 
        }

        fprintf(out, "OK %s %s\n", PROTOCOLO_NOME, PROTOCOLO_V);
        return 0;

    case CMD_LIST:
        if (n != 1) { 
            escreve_erro(out, ERRO_COMANDO_DESCONHECIDO); 
            return 0; 
        }

        cmd_list(ctx, out);
        return 0;

    case CMD_ALL:
        if (n != 1) { 
            escreve_erro(out, ERRO_COMANDO_DESCONHECIDO); 
            return 0; 
        }

        cmd_all(ctx, out);
        return 0;

    case CMD_GET:
        if (n != 2) { 
            escreve_erro(out, ERRO_COMANDO_DESCONHECIDO); 
            return 0; 
        }

        cmd_get(ctx, tok[1], out);
        return 0;

    case CMD_INTERVAL:
        if (n > 2)  { 
            escreve_erro(out, ERRO_COMANDO_DESCONHECIDO); 
            return 0; 
        }

        cmd_interval(ctx, n == 2 ? tok[1] : NULL, out);
        return 0;

    case CMD_QUIT:
        if (n != 1) { 
            escreve_erro(out, ERRO_COMANDO_DESCONHECIDO); 
            return 0; 
        }

        fputs("OK bye\n", out);
        return 1;                     /* encerra a conexao */

    case CMD_DESCONHECIDO:
    default:
        escreve_erro(out, ERRO_COMANDO_DESCONHECIDO);
        return 0;
    }
}