/* comum/protocolo.h -- definicoes compartilhadas pelo daemon e pela interface
 *
 * Tudo o que os dois lados precisam combinar fica aqui: o caminho do socket,
 * o tamanho maximo de uma linha e os codigos de erro. O formato das mensagens
 * esta descrito em PROTOCOLO.md.
 */
#ifndef PROTOCOLO_H
#define PROTOCOLO_H

#define NOME_SOCKET   "sensor_hub.sock"  // Nome do fd do socket Unix
#define MAX_CLIENTS    8                // maximo de clientes simultaneos
#define MAX_LINHA     512                // bytes por mensagem, contando o '\n'
#define PROTOCOLO_V   "1"              // Versao do protocolo (para HELLO)
#define MAX_TOKENS     2                 // maximo de argumentos por comando

/* Codigos de erro (ERRO <codigo> <mensagem>) -- ver PROTOCOLO.md */
enum {
    ERRO_COMANDO_DESCONHECIDO = 400,
    ERRO_ID_NAO_ENCONTRADO = 404,
    ERRO_LINHA_MUITO_LONGA = 413,
    ERRO_PARAMETRO_INVALIDO = 422,
    ERRO_INTERNO = 500,
    ERRO_DAEMON_SOBRECARGADO = 503
};

/* Tipos de comando*/
typedef enum {
    CMD_HELLO,
    CMD_LIST,
    CMD_ALL,
    CMD_GET,
    CMD_INTERVAL,
    CMD_QUIT,
    CMD_DESCONHECIDO
} cmd_t;

/* ------------------------Funções de consulta---------------------------- */

/* =========================================================================
 * TRATAMENTO DE COMANDO
 * -------------------------------------------------------------------------
 * Recebe uma linha JA sem o '\n' e preenche 'resp' com a resposta
 * (tambem sem '\n' -- quem adiciona o '\n' e o atende_cliente).
 * Retorna 0 para continuar a conexão; 1 para encerrar (QUIT)
 * ========================================================================= */
int trata_comando(char *linha, char *resp, size_t tam);

/* =========================================================================
 * FORMATA ERRO
 * -------------------------------------------------------------------------
 * Recebe um código de erro e preenche 'resp' com a mensagem correspondente.
 * ========================================================================= */
void resposta_erro(char *resp, size_t tam, int codigo);


/* ------------------------Funções internas---------------------------- */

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
static inline void caminho_socket(char *buf, size_t tam);

/* =========================================================================
 * PARSE DE COMANDO PARA INTEIRO
 * -------------------------------------------------------------------------
 * Recebe uma string e retorna o comando correspondente (enum cmd_t).
 * ========================================================================= */
static cmd_t parse_cmd(const char *s);

/* =========================================================================
 * TOKENIZACAO DE LINHA
 * -------------------------------------------------------------------------
 * Recebe uma linha e preenche o vetor tok com os 'tokens'(substrings), usando
 * como delimitadores os caracteres ' ' e '\t'. Retorna o numero de tokens encontrados.
 * A funcao strtok_r() é usada para permitir reentrancia e evitar problemas com
 * chamadas concorrentes em threads.
 * A funcao modifica a string original, substituindo os delimitadores por '\0'.
 * ========================================================================= */
static int tokeniza(char *linha, char *tok[], int max_tok);

/* =========================================================================
 * PARSE DE INTEIRO
 * -------------------------------------------------------------------------
 * Recebe uma string e tenta converter para long. Se sucesso, retorna 0 e coloca 
 * o valor em *out. Se falha (string nao representa um inteiro valido), retorna -1.
 * ========================================================================= */
static int parse_int(const char *s, long *out);

static void resposta_hello(char *resp, size_t tam);

static int resposta_list(char *resp, size_t tam);

static int resposta_all(char *resp, size_t tam);

static int resposta_get(long id, char *resp, size_t tam);

static int resposta_interval(char *resp, size_t tam, const long *ms);

static int resposta_quit(char *resp, size_t tam);

#endif
