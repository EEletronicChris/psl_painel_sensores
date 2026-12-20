/* comum/protocolo.h -- definicoes compartilhadas pelo daemon e pela interface
 *
 * Tudo o que os dois lados precisam combinar fica aqui: o caminho do socket,
 * o tamanho maximo de uma linha e os codigos de erro. O formato das mensagens
 * esta descrito em PROTOCOLO.md.
 *
 * IMPORTANTE: este arquivo e compilado tambem pela interface GTK4 (Pessoa C).
 * Por isso ele NAO inclui nada de daemon/ (sensors.h, etc.) e nao declara
 * funcoes que so o servidor usa -- essas ficam em daemon/comandos.h.
 */
#ifndef PROTOCOLO_H
#define PROTOCOLO_H
 
#include <stddef.h>                      /* size_t */
 
#define NOME_SOCKET     "sensor_hub.sock"  /* nome do arquivo do socket Unix */
#define MAX_CLIENTS     8                  /* maximo de clientes simultaneos */
#define MAX_LINHA       512                /* bytes por mensagem, contando o '\n' */
#define PROTOCOLO_NOME  "SENSORHUB"        /* 1a palavra da resposta de HELLO */
#define PROTOCOLO_V     "1"                /* versao do protocolo (HELLO) */
 
/* Codigos de erro (ERR <codigo> <mensagem>) -- ver PROTOCOLO.md */
enum {
    ERRO_COMANDO_DESCONHECIDO = 400,
    ERRO_ID_NAO_ENCONTRADO    = 404,
    ERRO_LINHA_MUITO_LONGA    = 413,
    ERRO_PARAMETRO_INVALIDO   = 422,
    ERRO_INTERNO              = 500,
    ERRO_DAEMON_SOBRECARGADO  = 503
};
 
/**
 * @brief Constroi o caminho absoluto do socket de dominio Unix (AF_UNIX).
 *
 * Usa $XDG_RUNTIME_DIR (geralmente /run/user/<UID>) e, se a variavel nao
 * estiver definida, /tmp como fallback. Concatena com NOME_SOCKET.
 *
 * @param[out] buf Destino do caminho completo.
 * @param[in]  tam Tamanho de buf (incluindo o '\0').
 */
void caminho_socket(char *buf, size_t tam);
 
#endif
 