#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>
#include "protocolo.h"
#include "../daemon/sensors.h"

/* ---------- Tabela de erros ---------- */
typedef struct { 
    int codigo; 
    const char *msg; 
} ErroProtocolo;

// Tabela com todos os erros do protocolo
static const ErroProtocolo TABELA_ERROS[] = {
    {ERRO_COMANDO_DESCONHECIDO, "Comando desconhecido ou sintaxe inválida"},
    {ERRO_ID_NAO_ENCONTRADO, "id de sensor inexistente"},
    {ERRO_LINHA_MUITO_LONGA, "Linha maior que 512 bytes"},
    {ERRO_PARAMETRO_INVALIDO, "Argumento fora do intervalo ou com formato inválido"},
    {ERRO_INTERNO, "Erro interno do daemon"},
    {ERRO_DAEMON_SOBRECARGADO, "Daemon sobrecarregado (limite de clientes atingido) ou encerrando"},
};


/*===========================FUNÇÔES=======================================*/

/**
 * @brief Função auxiliar que constrói o caminho absoluto para o arquivo de socket de 
 * domínio Unix (AF_UNIX).
 * 
 * A função determina o diretório base para o socket priorizando o diretório de 
 * runtime do usuário definido pela variável de ambiente XDG_RUNTIME_DIR. 
 * Caso essa variável não esteja definida, utiliza o diretório temporário padrão (/tmp)
 * como fallback. Em seguida, concatena o diretório base com o nome do socket (NOME_SOCKET)
 * e armazena o resultado no buffer fornecido.
 * 
 * @note O uso de XDG_RUNTIME_DIR (geralmente /run/user/<UID>) é preferível 
 *       ao /tmp por questões de segurança (permissões restritas ao usuário) e 
 *       limpeza automática no logout. Ambientes containerizados (como Toolbox) 
 *       compartilham o mesmo XDG_RUNTIME_DIR do host.
 *
 * @param[out] buf Buffer de destino onde o caminho completo do socket será escrito.
 * @param[in]  tam Tamanho máximo do buffer buf (incluindo o terminador nulo).
 */
static inline void caminho_socket(char *buf, size_t tam) {
    const char *amb_var = getenv("XDG_RUNTIME_DIR");
    // Se a variável de ambiente não estiver definida, utiliza /tmp como fallback
    char *dir = amb_var ? amb_var : "/tmp";
    snprintf(buf, tam, "%s/%s", dir, NOME_SOCKET);
}

/* =========================================================================
 * FORMATA ERRO
 * -------------------------------------------------------------------------
 * Recebe um código de erro e preenche 'resp' com a mensagem correspondente.
 * ========================================================================= */
void resposta_erro(char *resp, size_t tam, int codigo) {
    const char *m = "erro desconhecido";    // Fallback seguro

    // Procura o código na tabela
    for (size_t i = 0; i < sizeof TABELA_ERROS / sizeof TABELA_ERROS[0]; i++) {
        if (TABELA_ERROS[i].codigo == codigo) { 
            m = TABELA_ERROS[i].msg; 
            break; 
        }
    }

    // Formata a resposta final
    snprintf(resp, tam, "ERRO %d %s\n", codigo, m);
}


/* =========================================================================
 * TRATAMENTO DE COMANDO
 * -------------------------------------------------------------------------
 * Recebe uma linha JA sem o '\n' e preenche 'resp' com a resposta
 * (tambem sem '\n' -- quem adiciona o '\n' e o atende_cliente).
 * Retorna 0 para continuar a conexão; 1 para encerrar (QUIT)
 * ========================================================================= */
int trata_comando(char *linha, char *resp, size_t tam) {
    // Vetor de strings para armazenar os tokens(argumentos) da linha de comando.
    char *tok[MAX_TOKENS];
    int n = tokeniza(linha, tok, MAX_TOKENS); // número de tokens encontrados na linha
    if (n == 0) {                                   /* linha vazia */
        resposta_erro(resp, tam, ERRO_COMANDO_DESCONHECIDO);
        return 0;
    }

    /* converte o primeiro token para enum cmd_t e decide ação em switch case,
     * parecido com máquina de estados.
    */
    cmd_t cmd = parse_cmd(tok[0]);   
    switch (cmd) {
        case CMD_HELLO:
        if (n != 1) {
            resposta_erro(resp, tam, ERRO_COMANDO_DESCONHECIDO);
        }
        resposta_hello(resp, tam);   /* monta OK SENSORHUB <versão> */

        case CMD_LIST:
        if (n != 1) { 
            resposta_erro(resp, tam, ERRO_COMANDO_DESCONHECIDO);
        }

        // Possível bug se cmd_list retornar 1
        return resposta_list(resp, tam);                 /* monta OK n + linhas */

        case CMD_ALL:
        if (n != 1) { 
            resposta_erro(resp, tam, ERRO_COMANDO_DESCONHECIDO);
        }
        // Possível bug se cmd_all retornar 1
        return resposta_all(resp, tam);

        case CMD_GET:
        /* Erro 400, comando desconhecido*/
        long id;
        if (n != 2 || parse_int(tok[1], &id) < 0 || id < 0 || id >= SENSORS_UNIDADE_MAX) { 
            resposta_erro(resp, tam, ERRO_COMANDO_DESCONHECIDO);
            return 0; 
        }
        // Possível bug se cmd_get retornar 1
        return resposta_get(id, resp, tam);

        case CMD_INTERVAL:
        if (n == 1)
            return resposta_interval(resp, tam, NULL); /* OK <ms atual> */
        if (n == 2) {
            long ms;
            if (parse_int(tok[1], &ms) < 0){ 
                resposta_erro(resp, tam, ERRO_COMANDO_DESCONHECIDO);
                return 0; 
            }
            if (ms < 100 || ms > 60000){ 
                resposta_erro(resp, tam, ERRO_PARAMETRO_INVALIDO); 
                return 0; 
            }
            return resposta_interval(resp, tam, (const long *)&ms);   /* altera global, OK <ms> */
        }
        resposta_erro(resp, tam, ERRO_COMANDO_DESCONHECIDO);
        return 0;

        case CMD_QUIT:
        if (n != 1) { 
            resposta_erro(resp, tam, ERRO_COMANDO_DESCONHECIDO); 
            return 0; 
        }
        snprintf(resp, tam, "OK bye");
        return 1;                                    /* encerra a conexão */
        
        default:
        resposta_erro(resp, tam, ERRO_COMANDO_DESCONHECIDO);
        return 0;
    }
    return 0;
}

/* =========================================================================
 * PARSE DE COMANDO PARA INTEIRO
 * -------------------------------------------------------------------------
 * Recebe uma string e retorna o comando correspondente (enum cmd_t).
 * ========================================================================= */
static cmd_t parse_cmd(const char *s) {
    if (strcmp(s, "HELLO") == 0) return CMD_HELLO;
    if (strcmp(s, "LIST") == 0) return CMD_LIST;
    if (strcmp(s, "ALL") == 0) return CMD_ALL;
    if (strcmp(s, "GET") == 0) return CMD_GET;
    if (strcmp(s, "INTERVAL") == 0) return CMD_INTERVAL;
    if (strcmp(s, "QUIT") == 0) return CMD_QUIT;
}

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

/* =========================================================================
 * PARSE DE INTEIRO
 * -------------------------------------------------------------------------
 * Recebe uma string e tenta converter para long. Se sucesso, retorna 0 e coloca 
 * o valor em *out. Se falha (string nao representa um inteiro valido), retorna -1.
 * ========================================================================= */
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
 * MONTA RESPOSTA HELLO
 * -------------------------------------------------------------------------
 * Recebe um buffer, seu tamanho, e preenche com a resposta do comando HELLO.
 * ========================================================================= */
static void resposta_hello(char *resp, size_t tam) {
    snprintf(resp, tam, "OK SENSORHUB %s", PROTOCOLO_V);
}

/* =========================================================================
 * MONTA RESPOSTA PARA LIST
 * -------------------------------------------------------------------------
 * Recebe um buffer, seu tamanho, e preenche com a resposta do comando LIST.
 * Retorna 0 em sucesso.
 * ========================================================================= */
static int resposta_list(char *resp, size_t tam) {
    SensorMeta *lista = NULL;
    size_t qtd = 0;
    int ret = sensors_listar(NULL, &lista, &qtd);
    if (ret < 0) {
        resposta_erro(resp, tam, ERRO_INTERNO);
        return 0;
    }

    // Monta a resposta inicial com "OK <qtd>"
    int n = snprintf(resp, tam, "OK %zu\n", qtd);
    if (n < 0 || (size_t)n >= tam) {
        free(lista);
        resposta_erro(resp, tam, ERRO_INTERNO);
        return 0;
    }

    // Adiciona cada sensor à resposta
    for (size_t i = 0; i < qtd; i++) {
        int m = snprintf(resp + n, tam - n, "%s %s %s %s\n",
                         lista[i].id,
                         lista[i].tipo,
                         lista[i].unidade,
                         lista[i].label);
        if (m < 0 || (size_t)m >= tam - n) {
            free(lista);
            resposta_erro(resp, tam, ERRO_INTERNO);
            return 0;
        }
        n += m;
    }

    // Garante que a string esteja terminada sem \n
    resp[n] = '\0';  
    free(lista);
    return 0;
}

/* =========================================================================
 * MONTA RESPOSTA PARA ALL
 * -------------------------------------------------------------------------
 * Recebe um buffer, seu tamanho, e preenche com a resposta do comando ALL.
 * A resposta inclui o timestamp e os valores de todos os sensores.
 * Retorna 0 em sucesso.
 * ========================================================================= */
static int resposta_all(char *resp, size_t tam) {
    SensorSnapshot snap;
    int ret = sensors_snapshot(NULL, &snap);
    if (ret < 0) {
        resposta_erro(resp, tam, ERRO_INTERNO);
        return 0;
    }

    // Monta a resposta inicial com "OK <qtd> <ts_ms>"
    int n = snprintf(resp, tam, "OK %zu %ld\n", snap.qtd, snap.ts_ms);
    if (n < 0 || (size_t)n >= tam) {
        sensors_liberar_snapshot(&snap);
        resposta_erro(resp, tam, ERRO_INTERNO);
        return 0;
    }

    // Adiciona cada sensor à resposta
    for (size_t i = 0; i < snap.qtd; i++) {
        SensorLeitura *item = &snap.itens[i];
        int m = snprintf(resp + n, tam - n, "%s %s\n",
                         item->id,
                         item->valor_str);
        if (m < 0 || (size_t)m >= tam - n) {
            sensors_liberar_snapshot(&snap);
            resposta_erro(resp, tam, ERRO_INTERNO);
            return 0;
        }
        n += m;
    }

    sensors_liberar_snapshot(&snap);
    resp[n] = '\0';
    return 0;
}

/* =========================================================================
 * MONTA RESPOSTA PARA GET
 * -------------------------------------------------------------------------
 * Recebe um buffer, seu tamanho, e preenche com a resposta do comando GET <id>.
 * A resposta inclui o valor do sensor solicitado.
 * Retorna 0 em sucesso.
 * ========================================================================= */
static int resposta_get(long id, char *resp, size_t tam) {
    SensorLeitura leitura;
    int64_t ts_ms;
    int ret = sensors_obter_um(NULL, (const char *)&id, &leitura, &ts_ms);
    if (ret < 0) {
        resposta_erro(resp, tam, ERRO_ID_NAO_ENCONTRADO);
        return 0;
    }

    // Monta a resposta com "OK <id> <valor_str> <ts_ms>"
    int n = snprintf(resp, tam, "OK %s %s %ld\n", leitura.id, leitura.valor_str, ts_ms);
    if (n < 0 || (size_t)n >= tam) {
        resposta_erro(resp, tam, ERRO_INTERNO);
        return 0;
    }

    resp[n] = '\0';
    return 0;
}

/* =========================================================================
 * MONTA RESPOSTA PARA INTERVAL
 * -------------------------------------------------------------------------
 * Recebe um buffer, seu tamanho, e preenche com a resposta do comando INTERVAL.
 * A resposta inclui o valor do intervalo solicitado.
 * Retorna 0 em sucesso.
 * ========================================================================= */
static int resposta_interval(char *resp, size_t tam, const long *ms) {
    
    // Consulta do intervalo atual se ms for NULL
    if (ms == NULL) {
        int intervalo_ms = sensors_obter_intervalo(NULL);
        if (intervalo_ms < 0) {
            resposta_erro(resp, tam, ERRO_INTERNO);
            return 0;
        }
        snprintf(resp, tam, "OK %d\n", intervalo_ms);
    } 
    // Se não, então altera o intervalo para o valor fornecido
    else {
        // Alteração do intervalo
        int ret = sensors_alterar_intervalo(NULL, *ms);
        if (ret < 0) {
            resposta_erro(resp, tam, ERRO_PARAMETRO_INVALIDO);
            return 0;
        }
        snprintf(resp, tam, "OK %ld\n", *ms);
    }

    return 0;
}

/* =========================================================================
 * MONTA RESPOSTA PARA QUIT
 * -------------------------------------------------------------------------
 * Recebe um buffer, seu tamanho, e preenche com a resposta do comando QUIT.
 * A resposta inclui a mensagem de despedida.
 * Retorna 1 para encerrar a conexão.
 * ========================================================================= */
static int resposta_quit(char *resp, size_t tam){
    snprintf(resp, tam, "OK bye\n");
    return 1; // Indica que a conexão deve ser encerrada
}