#define _POSIX_C_SOURCE 200809L

#include "sensors.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

int main(void) {
    SensorsCtx *ctx = sensors_criar(500);
    if (!ctx || sensors_iniciar(ctx) != 0)
        return 1;

    SensorMeta *lista = NULL;
    size_t qtd = 0;
    if (sensors_listar(ctx, &lista, &qtd) == 0) {
        printf("OK %zu\n", qtd);
        for (size_t i = 0; i < qtd; i++)
            printf("SENSOR %s %s %s %s\n",
                   lista[i].id, lista[i].tipo, lista[i].unidade, lista[i].label);
        free(lista);
    }

    sleep(1);
    sensors_definir_intervalo(ctx, 200);
    struct timespec pausa = { .tv_sec = 0, .tv_nsec = 500000000L };
    nanosleep(&pausa, NULL);

    SensorSnapshot snap;
    if (sensors_snapshot(ctx, &snap) == 0) {
        printf("OK %zu %" PRId64 "\n", snap.qtd, snap.ts_ms);
        for (size_t i = 0; i < snap.qtd; i++)
            printf("VAL %s %s\n", snap.itens[i].id, snap.itens[i].valor_str);
        sensors_liberar_snapshot(&snap);
    }

    sensors_destruir(ctx);
    return 0;
}