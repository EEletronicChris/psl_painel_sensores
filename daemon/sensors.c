#define _POSIX_C_SOURCE 200809L

#include "sensors.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef enum {
    LEITURA_NUMERICA,
    LEITURA_ESTADO_BAT
} ModoLeitura;

/* Entrada interna de cada sensor descoberto (metadados imutaveis apos init). */
typedef struct {
    SensorMeta  meta;
    char        caminho[PATH_MAX];
    ModoLeitura modo;
    int64_t     divisor; /* 1 para unidade nativa; 1000 para uV -> mV */
} SensorDesc;

struct SensorsCtx {
    /* Imutaveis apos sensors_criar(): leitura livre de lock apos pthread_create */
    SensorDesc    *descs;
    size_t         qtd;

    /* Estado compartilhado protegido por mtx */
    pthread_mutex_t mtx;
    pthread_cond_t  cond;
    SensorLeitura  *leituras;
    int64_t         ts_ms;
    int             intervalo_ms;
    bool            intervalo_alterado;
    bool            encerrar;

    /* Controle da thread coletora */
    pthread_t       thread;
    bool            rodando;
};

/* ---------- Utilitarios de tempo, strings e arquivos ---------- */

static int64_t agora_realtime_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
        return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000L);
}

static struct timespec calcular_deadline_mono(int ms) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    return ts;
}

static void limpar_fim_linha(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' ||
                       s[len - 1] == ' '  || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
}

/* Remove quebras de linha no meio do texto (labels nao podem conter '\n'). */
static void sanitizar_label(const char *src, char *dst, size_t tam) {
    size_t j = 0;
    for (size_t i = 0; src[i] != '\0' && j + 1 < tam; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\n' || c == '\r')
            dst[j++] = ' ';
        else
            dst[j++] = (char)c;
    }
    dst[j] = '\0';
    limpar_fim_linha(dst);
}

/* Normaliza token para a gramatica [a-z0-9_.-] do PROTOCOLO.md. */
static void sanitizar_id_token(const char *src, char *dst, size_t tam) {
    size_t j = 0;
    for (size_t i = 0; src[i] != '\0' && j + 1 < tam; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\n' || c == '\r')
            break;
        if (c >= 'A' && c <= 'Z')
            dst[j++] = (char)(c - 'A' + 'a');
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                 c == '_' || c == '.' || c == '-')
            dst[j++] = (char)c;
        else
            dst[j++] = '_';
    }
    dst[j] = '\0';
}

/* Le uma linha de um arquivo virtual do /sys. Retorna 0 em sucesso, -1 em erro. */
static int ler_linha_sysfs(const char *caminho, char *buf, size_t tam) {
    FILE *fp = fopen(caminho, "r");
    if (!fp)
        return -1;
    char *res = fgets(buf, (int)tam, fp);
    fclose(fp);
    if (!res)
        return -1;
    limpar_fim_linha(buf);
    return buf[0] != '\0' ? 0 : -1;
}

static bool arquivo_existe(const char *caminho) {
    struct stat st;
    return stat(caminho, &st) == 0 && S_ISREG(st.st_mode);
}

static void liberar_scandir(struct dirent **lista, int n) {
    if (!lista)
        return;
    for (int i = 0; i < n; i++)
        free(lista[i]);
    free(lista);
}

/* ---------- Registro dinamico de sensores ---------- */

static int adicionar_sensor(SensorsCtx *ctx,
                            const char *id,
                            const char *tipo,
                            const char *unidade,
                            const char *label,
                            const char *caminho,
                            ModoLeitura modo,
                            int64_t divisor) {
    /* Evita IDs duplicados por seguranca */
    for (size_t i = 0; i < ctx->qtd; i++) {
        if (strcmp(ctx->descs[i].meta.id, id) == 0)
            return 0;
    }

    SensorDesc *novo = realloc(ctx->descs, (ctx->qtd + 1) * sizeof *novo);
    if (!novo)
        return -1;
    ctx->descs = novo;

    SensorDesc *d = &ctx->descs[ctx->qtd];
    memset(d, 0, sizeof *d);

    snprintf(d->meta.id, sizeof d->meta.id, "%s", id);
    snprintf(d->meta.tipo, sizeof d->meta.tipo, "%s", tipo);
    snprintf(d->meta.unidade, sizeof d->meta.unidade, "%s", unidade);
    sanitizar_label(label, d->meta.label, sizeof d->meta.label);
    if (d->meta.label[0] == '\0')
        snprintf(d->meta.label, sizeof d->meta.label, "%s", id);
    snprintf(d->caminho, sizeof d->caminho, "%s", caminho);
    d->modo = modo;
    d->divisor = divisor > 0 ? divisor : 1;

    ctx->qtd++;
    return 0;
}

/* ---------- Descoberta: /sys/class/thermal ---------- */

static void descobrir_thermal(SensorsCtx *ctx) {
    const char *base = "/sys/class/thermal";
    struct dirent **ents = NULL;
    int n = scandir(base, &ents, NULL, alphasort);
    if (n < 0)
        return;

    for (int i = 0; i < n; i++) {
        const char *nome = ents[i]->d_name;
        if (strncmp(nome, "thermal_zone", 12) != 0)
            continue;

        char path_temp[PATH_MAX];
        int r = snprintf(path_temp, sizeof path_temp, "%s/%s/temp", base, nome);
        if (r < 0 || (size_t)r >= sizeof path_temp || !arquivo_existe(path_temp))
            continue;

        char sufixo[32];
        sanitizar_id_token(nome + 12, sufixo, sizeof sufixo);
        if (sufixo[0] == '\0')
            continue;

        char id[SENSORS_ID_MAX];
        r = snprintf(id, sizeof id, "thermal.zone%s", sufixo);
        if (r < 0 || (size_t)r >= sizeof id)
            continue;

        char path_type[PATH_MAX];
        char label[SENSORS_LABEL_MAX];
        r = snprintf(path_type, sizeof path_type, "%s/%s/type", base, nome);
        if (r < 0 || (size_t)r >= sizeof path_type ||
            ler_linha_sysfs(path_type, label, sizeof label) != 0) {
            sanitizar_label(nome, label, sizeof label);
        }

        (void)adicionar_sensor(ctx, id, "temp", "mC", label, path_temp,
                               LEITURA_NUMERICA, 1);
    }
    liberar_scandir(ents, n);
}

/* ---------- Descoberta: /sys/class/hwmon ---------- */

typedef struct {
    char base[48];
    int  contagem;
} HwmonNomeVisto;

/* Resolve colisoes de hwmonN/name com sufixos _2, _3... (PROTOCOLO.md). */
static void resolver_nome_hwmon(HwmonNomeVisto **vistos, size_t *qtd_vistos,
                                const char *base, char *out, size_t tam_out) {
    for (size_t i = 0; i < *qtd_vistos; i++) {
        if (strcmp((*vistos)[i].base, base) == 0) {
            (*vistos)[i].contagem++;
            snprintf(out, tam_out, "%.*s_%d",
                     (int)(tam_out - 12), base, (*vistos)[i].contagem);
            return;
        }
    }

    HwmonNomeVisto *novo = realloc(*vistos, (*qtd_vistos + 1) * sizeof *novo);
    if (novo) {
        *vistos = novo;
        snprintf((*vistos)[*qtd_vistos].base, sizeof (*vistos)[0].base, "%s", base);
        (*vistos)[*qtd_vistos].contagem = 1;
        (*qtd_vistos)++;
    }
    snprintf(out, tam_out, "%s", base);
}

/* Casa "<prefixo><digitos>_input" e devolve "<prefixo><digitos>" em item_out. */
static bool casar_input_hwmon(const char *fname, const char *prefixo,
                              char *item_out, size_t tam_out) {
    size_t plen = strlen(prefixo);
    if (strncmp(fname, prefixo, plen) != 0)
        return false;

    const char *p = fname + plen;
    const char *dig = p;
    while (*p && isdigit((unsigned char)*p))
        p++;
    if (p == dig || strcmp(p, "_input") != 0)
        return false;

    size_t item_len = (size_t)(p - fname);
    if (item_len + 1 > tam_out)
        return false;
    memcpy(item_out, fname, item_len);
    item_out[item_len] = '\0';
    return true;
}

static void descobrir_hwmon(SensorsCtx *ctx) {
    const char *base = "/sys/class/hwmon";
    struct dirent **devs = NULL;
    int ndevs = scandir(base, &devs, NULL, alphasort);
    if (ndevs < 0)
        return;

    HwmonNomeVisto *vistos = NULL;
    size_t qtd_vistos = 0;

    for (int i = 0; i < ndevs; i++) {
        const char *hw = devs[i]->d_name;
        if (strncmp(hw, "hwmon", 5) != 0)
            continue;

        char dir_hw[PATH_MAX];
        int r = snprintf(dir_hw, sizeof dir_hw, "%s/%s", base, hw);
        if (r < 0 || (size_t)r >= sizeof dir_hw)
            continue;

        /* Le hwmonN/name para montar o prefixo do ID */
        char path_name[PATH_MAX];
        char raw_name[64];
        char base_name[48];
        r = snprintf(path_name, sizeof path_name, "%s/name", dir_hw);
        if (r > 0 && (size_t)r < sizeof path_name &&
            ler_linha_sysfs(path_name, raw_name, sizeof raw_name) == 0) {
            sanitizar_id_token(raw_name, base_name, sizeof base_name);
        } else {
            sanitizar_id_token(hw, base_name, sizeof base_name);
        }
        if (base_name[0] == '\0')
            sanitizar_id_token(hw, base_name, sizeof base_name);

        char dev_id[48];
        resolver_nome_hwmon(&vistos, &qtd_vistos, base_name, dev_id, sizeof dev_id);

        struct dirent **arqs = NULL;
        int narqs = scandir(dir_hw, &arqs, NULL, alphasort);
        if (narqs < 0)
            continue;

        for (int j = 0; j < narqs; j++) {
            const char *fn = arqs[j]->d_name;
            char item[24];
            const char *tipo = NULL;
            const char *unidade = NULL;

            if (casar_input_hwmon(fn, "temp", item, sizeof item)) {
                tipo = "temp";
                unidade = "mC";
            } else if (casar_input_hwmon(fn, "fan", item, sizeof item)) {
                tipo = "fan";
                unidade = "rpm";
            } else if (casar_input_hwmon(fn, "in", item, sizeof item)) {
                tipo = "volt";
                unidade = "mV";
            } else {
                continue;
            }

            char path_in[PATH_MAX];
            r = snprintf(path_in, sizeof path_in, "%s/%s", dir_hw, fn);
            if (r < 0 || (size_t)r >= sizeof path_in || !arquivo_existe(path_in))
                continue;

            char id[SENSORS_ID_MAX];
            r = snprintf(id, sizeof id, "hwmon.%s.%s", dev_id, item);
            if (r < 0 || (size_t)r >= sizeof id)
                continue;

            char path_lbl[PATH_MAX];
            char label[SENSORS_LABEL_MAX];
            r = snprintf(path_lbl, sizeof path_lbl, "%s/%s_label", dir_hw, item);
            if (r < 0 || (size_t)r >= sizeof path_lbl ||
                ler_linha_sysfs(path_lbl, label, sizeof label) != 0) {
                snprintf(label, sizeof label, "%s %s", dev_id, item);
            }

            (void)adicionar_sensor(ctx, id, tipo, unidade, label, path_in,
                                   LEITURA_NUMERICA, 1);
        }
        liberar_scandir(arqs, narqs);
    }

    free(vistos);
    liberar_scandir(devs, ndevs);
}

/* ---------- Descoberta: /sys/class/power_supply/BAT* ---------- */

static void descobrir_baterias(SensorsCtx *ctx) {
    const char *base = "/sys/class/power_supply";
    struct dirent **ents = NULL;
    int n = scandir(base, &ents, NULL, alphasort);
    if (n < 0)
        return;

    static const struct {
        const char *arquivo;
        const char *tipo;
        const char *unidade;
        const char *label;
        ModoLeitura modo;
        int64_t     divisor;
    } attrs[] = {
        { "capacity",    "pct",    "pct", "Capacidade da bateria", LEITURA_NUMERICA,   1    },
        { "status",      "state",  "-",   "Estado da bateria",     LEITURA_ESTADO_BAT, 1    },
        { "voltage_now", "volt",   "mV",  "Tensao da bateria",     LEITURA_NUMERICA,   1000 },
        { "power_now",   "power",  "uW",  "Potencia da bateria",   LEITURA_NUMERICA,   1    },
        { "energy_now",  "energy", "uWh", "Energia da bateria",    LEITURA_NUMERICA,   1    }
    };

    for (int i = 0; i < n; i++) {
        const char *bat = ents[i]->d_name;
        if (strncmp(bat, "BAT", 3) != 0)
            continue;

        char bat_tok[24];
        sanitizar_id_token(bat, bat_tok, sizeof bat_tok);
        if (bat_tok[0] == '\0')
            continue;

        for (size_t a = 0; a < sizeof attrs / sizeof attrs[0]; a++) {
            char path[PATH_MAX];
            int r = snprintf(path, sizeof path, "%s/%s/%s",
                             base, bat, attrs[a].arquivo);
            if (r < 0 || (size_t)r >= sizeof path || !arquivo_existe(path))
                continue;

            char id[SENSORS_ID_MAX];
            r = snprintf(id, sizeof id, "bat.%s.%s", bat_tok, attrs[a].arquivo);
            if (r < 0 || (size_t)r >= sizeof id)
                continue;

            (void)adicionar_sensor(ctx, id, attrs[a].tipo, attrs[a].unidade,
                                   attrs[a].label, path,
                                   attrs[a].modo, attrs[a].divisor);
        }
    }
    liberar_scandir(ents, n);
}

/* ---------- Leitura de um ciclo completo ---------- */

static void ler_sensor_individual(const SensorDesc *d, SensorLeitura *out) {
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%s", d->meta.id);
    snprintf(out->valor_str, sizeof out->valor_str, "na");
    out->disponivel = false;

    char raw[64];
    if (ler_linha_sysfs(d->caminho, raw, sizeof raw) != 0)
        return;

    if (d->modo == LEITURA_ESTADO_BAT) {
        char tok[SENSORS_VALOR_MAX];
        sanitizar_id_token(raw, tok, sizeof tok);
        if (tok[0] == '\0')
            return;
        snprintf(out->valor_str, sizeof out->valor_str, "%s", tok);
        out->disponivel = true;
        return;
    }

    errno = 0;
    char *fim = NULL;
    long long v = strtoll(raw, &fim, 10);
    if (errno != 0 || fim == raw)
        return;
    while (*fim == ' ' || *fim == '\t')
        fim++;
    if (*fim != '\0')
        return;

    int64_t escalado = (int64_t)v / d->divisor;
    out->valor_num = escalado;
    out->disponivel = true;
    snprintf(out->valor_str, sizeof out->valor_str, "%" PRId64, escalado);
}

/* Executa todas as leituras em buffer local e publica atomicamente sob mutex. */
static void executar_coleta(SensorsCtx *ctx, SensorLeitura *scratch) {
    for (size_t i = 0; i < ctx->qtd; i++)
        ler_sensor_individual(&ctx->descs[i], &scratch[i]);

    int64_t ts = agora_realtime_ms();

    pthread_mutex_lock(&ctx->mtx);
    if (ctx->qtd > 0)
        memcpy(ctx->leituras, scratch, ctx->qtd * sizeof *scratch);
    ctx->ts_ms = ts;
    pthread_mutex_unlock(&ctx->mtx);
}

static void *thread_coletora(void *arg) {
    SensorsCtx *ctx = (SensorsCtx *)arg;
    SensorLeitura *scratch = NULL;

    if (ctx->qtd > 0) {
        scratch = calloc(ctx->qtd, sizeof *scratch);
        if (!scratch) {
            fprintf(stderr, "psensoresd: falha ao alocar buffer da thread coletora\n");
            return NULL;
        }
    }

    for (;;) {
        pthread_mutex_lock(&ctx->mtx);
        while (!ctx->encerrar) {
            struct timespec deadline = calcular_deadline_mono(ctx->intervalo_ms);
            int rc = pthread_cond_timedwait(&ctx->cond, &ctx->mtx, &deadline);
            if (ctx->encerrar)
                break;
            if (ctx->intervalo_alterado) {
                ctx->intervalo_alterado = false;
                break; /* coleta imediatamente e aplica o novo periodo */
            }
            if (rc == ETIMEDOUT)
                break;
        }
        bool sair = ctx->encerrar;
        pthread_mutex_unlock(&ctx->mtx);

        if (sair)
            break;

        executar_coleta(ctx, scratch);
    }

    free(scratch);
    return NULL;
}

/* ---------- API publica ---------- */

SensorsCtx *sensors_criar(int intervalo_ms) {
    if (intervalo_ms <= 0)
        intervalo_ms = SENSORS_INTERVALO_PADRAO_MS;
    if (intervalo_ms < SENSORS_INTERVALO_MIN_MS ||
        intervalo_ms > SENSORS_INTERVALO_MAX_MS) {
        errno = EINVAL;
        return NULL;
    }

    SensorsCtx *ctx = calloc(1, sizeof *ctx);
    if (!ctx)
        return NULL;

    ctx->intervalo_ms = intervalo_ms;

    if (pthread_mutex_init(&ctx->mtx, NULL) != 0) {
        free(ctx);
        return NULL;
    }

    pthread_condattr_t cattr;
    if (pthread_condattr_init(&cattr) != 0) {
        pthread_mutex_destroy(&ctx->mtx);
        free(ctx);
        return NULL;
    }
    pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
    if (pthread_cond_init(&ctx->cond, &cattr) != 0) {
        pthread_condattr_destroy(&cattr);
        pthread_mutex_destroy(&ctx->mtx);
        free(ctx);
        return NULL;
    }
    pthread_condattr_destroy(&cattr);

    /* Descoberta dinamica: ausencias em /sys sao ignoradas sem erro */
    descobrir_thermal(ctx);
    descobrir_hwmon(ctx);
    descobrir_baterias(ctx);

    if (ctx->qtd > 0) {
        ctx->leituras = calloc(ctx->qtd, sizeof *ctx->leituras);
        if (!ctx->leituras) {
            sensors_destruir(ctx);
            return NULL;
        }
        SensorLeitura *init_buf = calloc(ctx->qtd, sizeof *init_buf);
        if (!init_buf) {
            sensors_destruir(ctx);
            return NULL;
        }
        executar_coleta(ctx, init_buf);
        free(init_buf);
    } else {
        ctx->ts_ms = agora_realtime_ms();
        fprintf(stderr, "psensoresd: aviso: nenhum sensor encontrado em /sys\n");
    }

    fprintf(stderr, "psensoresd: %zu sensor(es) descoberto(s) (intervalo=%d ms)\n",
            ctx->qtd, ctx->intervalo_ms);
    return ctx;
}

int sensors_iniciar(SensorsCtx *ctx) {
    if (!ctx)
        return -1;
    if (ctx->rodando)
        return 0;

    pthread_mutex_lock(&ctx->mtx);
    ctx->encerrar = false;
    pthread_mutex_unlock(&ctx->mtx);

    int rc = pthread_create(&ctx->thread, NULL, thread_coletora, ctx);
    if (rc != 0) {
        errno = rc;
        return -1;
    }
    ctx->rodando = true;
    return 0;
}

void sensors_parar(SensorsCtx *ctx) {
    if (!ctx || !ctx->rodando)
        return;

    pthread_mutex_lock(&ctx->mtx);
    ctx->encerrar = true;
    pthread_cond_signal(&ctx->cond);
    pthread_mutex_unlock(&ctx->mtx);

    pthread_join(ctx->thread, NULL);
    ctx->rodando = false;
}

void sensors_destruir(SensorsCtx *ctx) {
    if (!ctx)
        return;
    sensors_parar(ctx);
    pthread_cond_destroy(&ctx->cond);
    pthread_mutex_destroy(&ctx->mtx);
    free(ctx->leituras);
    free(ctx->descs);
    free(ctx);
}

int sensors_listar(const SensorsCtx *ctx, SensorMeta **out_lista, size_t *out_qtd) {
    if (!ctx || !out_lista || !out_qtd) {
        errno = EINVAL;
        return -1;
    }

    *out_qtd = ctx->qtd;
    if (ctx->qtd == 0) {
        *out_lista = NULL;
        return 0;
    }

    SensorMeta *lista = malloc(ctx->qtd * sizeof *lista);
    if (!lista)
        return -1;

    /* Metadados sao imutaveis apos sensors_criar(), nao precisam de mutex */
    for (size_t i = 0; i < ctx->qtd; i++)
        lista[i] = ctx->descs[i].meta;

    *out_lista = lista;
    return 0;
}

int sensors_snapshot(SensorsCtx *ctx, SensorSnapshot *out_snap) {
    if (!ctx || !out_snap) {
        errno = EINVAL;
        return -1;
    }

    memset(out_snap, 0, sizeof *out_snap);
    SensorLeitura *copia = NULL;

    if (ctx->qtd > 0) {
        copia = malloc(ctx->qtd * sizeof *copia);
        if (!copia)
            return -1;
    }

    pthread_mutex_lock(&ctx->mtx);
    out_snap->ts_ms = ctx->ts_ms;
    out_snap->qtd = ctx->qtd;
    if (ctx->qtd > 0)
        memcpy(copia, ctx->leituras, ctx->qtd * sizeof *copia);
    pthread_mutex_unlock(&ctx->mtx);

    out_snap->itens = copia;
    return 0;
}

void sensors_liberar_snapshot(SensorSnapshot *snap) {
    if (!snap)
        return;
    free(snap->itens);
    snap->itens = NULL;
    snap->qtd = 0;
    snap->ts_ms = 0;
}

int sensors_obter_um(SensorsCtx *ctx, const char *id,
                     SensorLeitura *out_leitura, int64_t *out_ts_ms) {
    if (!ctx || !id || !out_leitura) {
        errno = EINVAL;
        return -1;
    }

    size_t idx = ctx->qtd;
    for (size_t i = 0; i < ctx->qtd; i++) {
        if (strcmp(ctx->descs[i].meta.id, id) == 0) {
            idx = i;
            break;
        }
    }
    if (idx == ctx->qtd) {
        errno = ENOENT;
        return -1;
    }

    pthread_mutex_lock(&ctx->mtx);
    *out_leitura = ctx->leituras[idx];
    if (out_ts_ms)
        *out_ts_ms = ctx->ts_ms;
    pthread_mutex_unlock(&ctx->mtx);
    return 0;
}

int sensors_obter_intervalo(SensorsCtx *ctx) {
    if (!ctx)
        return -1;
    pthread_mutex_lock(&ctx->mtx);
    int ms = ctx->intervalo_ms;
    pthread_mutex_unlock(&ctx->mtx);
    return ms;
}

int sensors_definir_intervalo(SensorsCtx *ctx, int intervalo_ms) {
    if (!ctx || intervalo_ms < SENSORS_INTERVALO_MIN_MS ||
        intervalo_ms > SENSORS_INTERVALO_MAX_MS) {
        errno = EINVAL;
        return -1;
    }

    pthread_mutex_lock(&ctx->mtx);
    ctx->intervalo_ms = intervalo_ms;
    ctx->intervalo_alterado = true;
    pthread_cond_signal(&ctx->cond);
    pthread_mutex_unlock(&ctx->mtx);
    return 0;
}
