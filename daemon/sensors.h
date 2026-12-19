#ifndef SENSORS_H
#define SENSORS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SENSORS_ID_MAX      65   /* ate 64 chars + '\0' (PROTOCOLO.md) */
#define SENSORS_TIPO_MAX    16
#define SENSORS_UNIDADE_MAX 8
#define SENSORS_LABEL_MAX   128
#define SENSORS_VALOR_MAX   32   /* inteiro decimal, token de estado ou "na" */

#define SENSORS_INTERVALO_MIN_MS     100
#define SENSORS_INTERVALO_MAX_MS     60000
#define SENSORS_INTERVALO_PADRAO_MS  1000

/* Contexto opaco: a Pessoa B nunca acessa o mutex ou os campos internos. */
typedef struct SensorsCtx SensorsCtx;

/* Metadados estaticos (usado pelo comando LIST). */
typedef struct {
    char id[SENSORS_ID_MAX];
    char tipo[SENSORS_TIPO_MAX];
    char unidade[SENSORS_UNIDADE_MAX];
    char label[SENSORS_LABEL_MAX];
} SensorMeta;

/* Leitura individual (usado por ALL e GET). */
typedef struct {
    char    id[SENSORS_ID_MAX];
    bool    disponivel;               /* false => valor_str == "na" */
    int64_t valor_num;                /* valido se disponivel && nao for "state" */
    char    valor_str[SENSORS_VALOR_MAX]; /* pronto para enviar no protocolo */
} SensorLeitura;

/* Snapshot consistente de todos os sensores sob um mesmo timestamp. */
typedef struct {
    int64_t        ts_ms;             /* CLOCK_REALTIME em milissegundos */
    size_t         qtd;
    SensorLeitura *itens;             /* NULL se qtd == 0 */
} SensorSnapshot;

/* Ciclo de vida ----------------------------------------------------------- */

/* Descobre sensores em /sys, faz uma coleta inicial e prepara o estado.
 * Retorna NULL em erro fatal (ex.: falta de memoria).
 * Se intervalo_ms for <= 0, usa SENSORS_INTERVALO_PADRAO_MS.
 * Nao falha se nenhum sensor for encontrado (comum em VMs). */
SensorsCtx *sensors_criar(int intervalo_ms);

/* Inicia a thread coletora periodica. Retorna 0 em sucesso, -1 em erro. */
int sensors_iniciar(SensorsCtx *ctx);

/* Sinaliza encerramento e faz pthread_join da thread coletora. */
void sensors_parar(SensorsCtx *ctx);

/* Garante parada da thread e libera toda a memoria e primitivas POSIX. */
void sensors_destruir(SensorsCtx *ctx);

/* Consultas thread-safe para a Pessoa B ----------------------------------- */

/* Copia os metadados imutaveis de todos os sensores descobertos (comando LIST).
 * O chamador deve liberar *out_lista com free() (pode ser NULL se *out_qtd == 0).
 * Retorna 0 em sucesso, -1 em erro (errno = ENOMEM). */
int sensors_listar(const SensorsCtx *ctx, SensorMeta **out_lista, size_t *out_qtd);

/* Copia um snapshot consistente de todos os valores sob mutex (comando ALL).
 * O chamador deve chamar sensors_liberar_snapshot(&snap) apos o uso.
 * Retorna 0 em sucesso, -1 em erro. */
int sensors_snapshot(SensorsCtx *ctx, SensorSnapshot *out_snap);

/* Libera a memoria interna de um snapshot obtido via sensors_snapshot(). */
void sensors_liberar_snapshot(SensorSnapshot *snap);

/* Consulta um unico sensor por id sob mutex (comando GET <id>).
 * Retorna 0 em sucesso, -1 se nao encontrado (errno = ENOENT, Error NO ENtry). */
int sensors_obter_um(SensorsCtx *ctx, const char *id,
                     SensorLeitura *out_leitura, int64_t *out_ts_ms);

/* Consulta o periodo atual de coleta em ms (comando INTERVAL). */
int sensors_obter_intervalo(SensorsCtx *ctx);

/* Altera o periodo de coleta globalmente e acorda a thread coletora
 * (comando INTERVAL <ms>).
 * Retorna 0 em sucesso, -1 com errno = EINVAL se fora de [100, 60000]. */
int sensors_definir_intervalo(SensorsCtx *ctx, int intervalo_ms);

#endif /* SENSORS_H */
