/* comum/protocolo.c -- parte do protocolo compartilhada por daemon e GUI */
#include <stdio.h>
#include <stdlib.h>
#include "protocolo.h"

/* Ver documentacao em protocolo.h */
void caminho_socket(char *buf, size_t tam) {
    const char *dir = getenv("XDG_RUNTIME_DIR");
    /* Variavel nao definida (ex.: unit de SISTEMA do systemd): usa /tmp */
    if (dir == NULL)
        dir = "/tmp";
    snprintf(buf, tam, "%s/%s", dir, NOME_SOCKET);
}