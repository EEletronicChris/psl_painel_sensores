/* comum/protocolo.h -- definicoes compartilhadas pelo daemon e pela interface
 *
 * Tudo o que os dois lados precisam combinar fica aqui: o caminho do socket,
 * o tamanho maximo de uma linha e os codigos de erro. O formato das mensagens
 * esta descrito em PROTOCOLO.md.
 */
#ifndef PROTOCOLO_H
#define PROTOCOLO_H

#include <stdio.h>
#include <stdlib.h>

#define NOME_SOCKET   "sensor_hub.sock"  // Nome do fd do socket Unix
#define MAX_LINHA     512                // bytes por mensagem, contando o '\n'

/* Codigos de erro (ERRO <codigo> <mensagem>) -- ver PROTOCOLO.md */
enum {
    ERRO_COMANDO_DESCONHECIDO = 400,
    ERRO_ID_NAO_ENCONTRADO = 404,
    ERRO_LINHA_MUITO_LONGA = 413,
    ERRO_PARAMETRO_INVALIDO = 422,
    ERRO_INTERNO = 500,
    ERRO_DAEMON_SOBRECARGADO = 503
};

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

#endif
