/* daemon/comandos.h -- tratamento dos comandos do protocolo (lado servidor)
 *
 * CONTRATO DE FORMATO: toda linha escrita aqui JA termina em '\n'.
 * Quem chama (atende_cliente) nao acrescenta nada: so envia os bytes.
 */
#ifndef COMANDOS_H
#define COMANDOS_H

#include <stddef.h>
#include <stdio.h>
#include "sensors.h"

/* =========================================================================
 * TRATAMENTO DE COMANDO
 * -------------------------------------------------------------------------
 * Recebe uma linha JA sem o '\n' (modificada no lugar pelo tokenizador) e
 * escreve em 'out' a resposta COMPLETA, uma ou varias linhas, cada uma
 * terminada em '\n'. Linha vazia nao gera resposta.
 *
 *   ctx : contexto de sensores criado por sensors_criar() (nunca NULL)
 *   out : FILE * de destino (na pratica, um open_memstream)
 *
 * Retorna 0 para continuar a conexao; 1 para encerra-la (QUIT).
 * ========================================================================= */
int trata_comando(SensorsCtx *ctx, char *linha, FILE *out);

/* =========================================================================
 * FORMATA ERRO
 * -------------------------------------------------------------------------
 * Preenche 'resp' com "ERR <codigo> <mensagem>\n" (ja com o '\n').
 * ========================================================================= */
void resposta_erro(char *resp, size_t tam, int codigo);

#endif