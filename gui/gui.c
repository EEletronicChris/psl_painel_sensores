#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#include <gtk/gtk.h>

#include "../comum/protocolo.h"

// gcc -Wall -Wextra -o gui gui.c ../comum/protocolo.c $(pkg-config --cflags --libs gtk4)

#define INTERVALO_MS   1000

// define uma classe "cabecalho" para aplicar o estilo
static const char *CSS =
    "label.cabecalho { font-weight: bold; }\n"
    "label.ok        { color: #26a269; font-weight: bold; }\n"
    "label.aviso     { color: #c64600; font-weight: bold; }\n"
    "label.erro      { color: #c01c28; font-weight: bold; }\n";

typedef struct {
    char id[65];
    char tipo[16];
    char unidade[8];
    char label[128];
} SensorMeta;

typedef struct {
    char id[65];
    char valor[32];
} SensorValor;

typedef struct {
    SensorMeta meta;
    GtkWidget *medicao;
    GtkWidget *status;
} LinhaSensor;

typedef struct {
    GtkWidget *janela, *spinner, *rot_status, *btn_atualizar, *scroll;
    LinhaSensor *sensores;
    size_t qtd_sensores;
    gboolean lista_carregada, ocupado, encerrando;
    guint fonte_timer;      /* id do temporizador (0 = pausado) */
    GThread *thread_ativa;  /* thread de E/S em andamento */
} Painel;

/* Pedido enviado para a thread de E/S e devolvido via g_idle_add */
typedef struct {
    Painel *painel;
    gboolean precisa_lista;
    gboolean sucesso;
    char *erro;
    SensorMeta *lista;
    size_t qtd_lista;
    SensorValor *valores;
    size_t qtd_valores;
} Pedido;

/* Comunicacao com o daemon (roda na thread de E/S) */

static int enviar_cmd(int fd, const char *cmd) {
    size_t n = strlen(cmd);

    // testa se o que foi enviado possui o tamanho (n) esperado
    return (write(fd, cmd, n) == (ssize_t)n) ? 0 : -1;
}

static gboolean ler_linha(FILE *fp, char *buf, size_t tam) {
    while (fgets(buf, (int)tam, fp) != NULL) {
        size_t len = strlen(buf);
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
            buf[--len] = '\0';
        if (len > 0)
            return TRUE;
    }
    buf[0] = '\0';
    return FALSE;
}

static void consultar_daemon(Pedido *ped) {
    struct sockaddr_un end;
    memset(&end, 0, sizeof(end));
    end.sun_family = AF_UNIX;
    caminho_socket(end.sun_path, sizeof(end.sun_path));

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        ped->erro = g_strdup_printf("Erro ao criar socket: %s", strerror(errno));
        return;
    }

    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    if (connect(fd, (struct sockaddr *)&end, sizeof(end)) < 0) {
        ped->erro = g_strdup_printf("Daemon indisponível (%s): %s", end.sun_path, strerror(errno));
        close(fd);
        return;
    }

    FILE *fp = fdopen(fd, "r");
    if (!fp) {
        ped->erro = g_strdup("Erro interno ao abrir stream do socket");
        close(fd);
        return;
    }

    char linha[MAX_LINHA];

    /* 1) Se ainda nao temos os sensores, faz HELLO e LIST */
    if (ped->precisa_lista) {
        char esperado[64];
        snprintf(esperado, sizeof(esperado), "OK %s %s", PROTOCOLO_NOME, PROTOCOLO_V);

        linha[0] = '\0';
        if (enviar_cmd(fd, "HELLO\n") < 0 || !ler_linha(fp, linha, sizeof(linha)) || strcmp(linha, esperado) != 0) {
            ped->erro = g_strdup_printf("Falha no HELLO: %s", linha[0] ? linha : "sem resposta");
            fclose(fp);
            return;
        }

        size_t qtd = 0;
        linha[0] = '\0';
        if (enviar_cmd(fd, "LIST\n") < 0 || !ler_linha(fp, linha, sizeof(linha)) || sscanf(linha, "OK %zu", &qtd) != 1) {
            ped->erro = g_strdup_printf("Falha no LIST: %s", linha[0] ? linha : "sem resposta");
            fclose(fp);
            return;
        }

        if (qtd > 0) {
            ped->lista = calloc(qtd, sizeof(*ped->lista));
            if (!ped->lista) {
                ped->erro = g_strdup("Sem memória para sensores");
                fclose(fp);
                return;
            }
            for (size_t i = 0; i < qtd; i++) {
                if (!ler_linha(fp, linha, sizeof(linha))) {
                    ped->erro = g_strdup("Resposta LIST incompleta");
                    fclose(fp);
                    return;
                }
                const char *p = (strncmp(linha, "SENSOR ", 7) == 0) ? linha + 7 : linha;
                SensorMeta *s = &ped->lista[ped->qtd_lista];
                int n = 0;
                if (sscanf(p, "%64s %15s %7s%n", s->id, s->tipo, s->unidade, &n) == 3) {
                    const char *lbl = p + n;
                    while (*lbl == ' ' || *lbl == '\t') lbl++;
                    snprintf(s->label, sizeof(s->label), "%s", *lbl ? lbl : s->id);
                    ped->qtd_lista++;
                }
            }
        }
    }

    /* 2) Leitura atual de todos os sensores (ALL) */
    size_t qtd = 0;
    linha[0] = '\0';
    if (enviar_cmd(fd, "ALL\n") < 0 || !ler_linha(fp, linha, sizeof(linha)) || sscanf(linha, "OK %zu", &qtd) != 1) {
        ped->erro = g_strdup_printf("Falha no ALL: %s", linha[0] ? linha : "sem resposta");
        fclose(fp);
        return;
    }
    // a partir da resposta "OK <qtd>" aloca ped->valores.
    if (qtd > 0) {
        ped->valores = calloc(qtd, sizeof(*ped->valores));
        if (!ped->valores) {
            ped->erro = g_strdup("Sem memória para leituras");
            fclose(fp);
            return;
        }
        for (size_t i = 0; i < qtd; i++) {
            if (!ler_linha(fp, linha, sizeof(linha))) {
                ped->erro = g_strdup("Resposta ALL incompleta");
                fclose(fp);
                return;
            }
            const char *p = (strncmp(linha, "VAL ", 4) == 0) ? linha + 4 : linha;
            SensorValor *v = &ped->valores[ped->qtd_valores];
            if (sscanf(p, "%64s %31s", v->id, v->valor) == 2)
                ped->qtd_valores++;
        }
    }

    if (enviar_cmd(fd, "QUIT\n") == 0)
        (void)ler_linha(fp, linha, sizeof(linha));

    ped->sucesso = TRUE;
    fclose(fp); /* tambem fecha o fd */
}

/*  Formatacao e montagem da grade (thread principal)  */

static void definir_classe(GtkWidget *w, const char *classe) {
    gtk_widget_remove_css_class(w, "ok");
    gtk_widget_remove_css_class(w, "aviso");
    gtk_widget_remove_css_class(w, "erro");
    if (classe)
        gtk_widget_add_css_class(w, classe);
}

static void formatar_leitura(const SensorMeta *m, const char *val,
                             char *med, size_t tmed,
                             char *st, size_t tst, const char **cls) {
    *cls = "ok";
    if (!val || strcmp(val, "na") == 0) {
        snprintf(med, tmed, "N/D");
        snprintf(st, tst, "Indisponível");
        *cls = "aviso";
        return;
    }
    if (strcmp(m->tipo, "state") == 0) {
        snprintf(med, tmed, "%s", val);
        snprintf(st, tst, "Bateria");
        *cls = (strcmp(val, "discharging") == 0) ? "aviso" : "ok";
        return;
    }

    long long num = strtoll(val, NULL, 10);
    if (strcmp(m->tipo, "temp") == 0) {
        double c = num / 1000.0;
        snprintf(med, tmed, "%.1f °C", c);
        if (c >= 85.0)      { snprintf(st, tst, "Alto");    *cls = "erro"; }
        else if (c >= 70.0) { snprintf(st, tst, "Elevado"); *cls = "aviso"; }
        else                { snprintf(st, tst, "Normal"); }
    } else if (strcmp(m->tipo, "fan") == 0) {
        snprintf(med, tmed, "%lld RPM", num);
        snprintf(st, tst, num > 0 ? "Ativa" : "Parada");
        if (num == 0) *cls = NULL;
    } else if (strcmp(m->tipo, "volt") == 0) {
        snprintf(med, tmed, "%.2f V", num / 1000.0);
        snprintf(st, tst, "OK");
    } else if (strcmp(m->tipo, "pct") == 0) {
        snprintf(med, tmed, "%lld %%", num);
        if (num <= 15)      { snprintf(st, tst, "Baixa");    *cls = "erro"; }
        else if (num <= 30) { snprintf(st, tst, "Moderada"); *cls = "aviso"; }
        else                { snprintf(st, tst, "Normal"); }
    } else if (strcmp(m->tipo, "power") == 0) {
        snprintf(med, tmed, "%.2f W", num / 1000000.0);
        snprintf(st, tst, "OK");
    } else if (strcmp(m->tipo, "energy") == 0) {
        snprintf(med, tmed, "%.2f Wh", num / 1000000.0);
        snprintf(st, tst, "OK");
    } else {
        snprintf(med, tmed, "%s %s", val, m->unidade);
        snprintf(st, tst, "OK");
    }
}

static void adicionar_linha(GtkWidget *grade, int lin,
                            const char *sensor,
                            const char *medicao,
                            const char *status,
                            gboolean cabecalho,
                            GtkWidget **out_med,
                            GtkWidget **out_st) {

    // cria as labels das colunas
    GtkWidget *col0 = gtk_label_new(sensor);
    GtkWidget *col1 = gtk_label_new(medicao);
    GtkWidget *col2 = gtk_label_new(status);

    // define alinhamento à esquerda para a coluna que possui o nome dos sensores
    gtk_widget_set_halign(col0, GTK_ALIGN_START);

    // define alinhamento à direita para a coluna que possui as medições
    gtk_widget_set_halign(col1, GTK_ALIGN_END);
    gtk_widget_set_halign(col2, GTK_ALIGN_END);

    // adiciona espaço entre a coluna de nome dos sensores e as demais colunas 
    // qunado a janela é redimensionada
    gtk_widget_set_hexpand(col0, TRUE);

    if (cabecalho) {
        gtk_widget_add_css_class(col0, "cabecalho");
        gtk_widget_add_css_class(col1, "cabecalho");
        gtk_widget_add_css_class(col2, "cabecalho");
    }

    // forma o grid
    gtk_grid_attach(GTK_GRID(grade), col0, 0, lin, 1, 1);
    gtk_grid_attach(GTK_GRID(grade), col1, 1, lin, 1, 1);
    gtk_grid_attach(GTK_GRID(grade), col2, 2, lin, 1, 1);

    if (out_med) *out_med = col1;
    if (out_st)  *out_st  = col2;
}

static void reconstruir_grade(Painel *p, const SensorMeta *lista, size_t qtd) {
    free(p->sensores);
    p->sensores = NULL;
    p->qtd_sensores = 0;

    GtkWidget *grade = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grade), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grade), 24);
    gtk_widget_set_margin_top(grade, 12);
    gtk_widget_set_margin_bottom(grade, 12);
    gtk_widget_set_margin_start(grade, 12);
    gtk_widget_set_margin_end(grade, 12);

    // Cabecalho
    adicionar_linha(grade, 0, "Sensor", "Medição", "Estado", TRUE, NULL, NULL);

    if (qtd == 0) {
        adicionar_linha(grade, 1, "Nenhum sensor encontrado", "--", "--", FALSE, NULL, NULL);
    } else {
        p->sensores = calloc(qtd, sizeof(*p->sensores));
        if (p->sensores) {
            p->qtd_sensores = qtd;
            for (size_t i = 0; i < qtd; i++) {
                p->sensores[i].meta = lista[i];
                char nome[220];
                snprintf(nome, sizeof(nome), "%s (%s)", lista[i].label, lista[i].id);
                adicionar_linha(grade, (int)(i + 1), nome, "--", "--", FALSE,
                                &p->sensores[i].medicao, &p->sensores[i].status);
            }
        }
    }

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(p->scroll), grade);
}

/*  Laco de eventos + thread de E/S  */

static gboolean ao_responder(gpointer data) {
    Pedido *ped = data;
    Painel *p = ped->painel;

    if (p->thread_ativa) {
        g_thread_join(p->thread_ativa);
        p->thread_ativa = NULL;     // libera o timer e o botão *Atualizar* para dispararem novas consultas
    }
    p->ocupado = FALSE;

    if (!p->encerrando) {
        gtk_spinner_stop(GTK_SPINNER(p->spinner));
        gtk_widget_set_sensitive(p->btn_atualizar, TRUE);

        if (!ped->sucesso) {
            p->lista_carregada = FALSE;     // força um novo HELLO + LIST quando o daemon voltar
            gtk_label_set_text(GTK_LABEL(p->rot_status), ped->erro ? ped->erro : "Daemon indisponível");   //exibe a mensagem de erro
            definir_classe(p->rot_status, "erro");
            for (size_t i = 0; i < p->qtd_sensores; i++) {
                gtk_label_set_text(GTK_LABEL(p->sensores[i].status), "Desconectado");
                definir_classe(p->sensores[i].status, "erro");
            }
        } else {
            if (ped->precisa_lista) {
                reconstruir_grade(p, ped->lista, ped->qtd_lista);
                p->lista_carregada = TRUE;
            }
            for (size_t i = 0; i < p->qtd_sensores; i++) {
                const char *val = "na";
                for (size_t j = 0; j < ped->qtd_valores; j++) {
                    if (strcmp(p->sensores[i].meta.id, ped->valores[j].id) == 0) {
                        val = ped->valores[j].valor;
                        break;
                    }
                }
                char med[64], st[64];
                const char *cls = NULL;
                formatar_leitura(&p->sensores[i].meta, val, med, sizeof(med), st, sizeof(st), &cls);
                gtk_label_set_text(GTK_LABEL(p->sensores[i].medicao), med);
                gtk_label_set_text(GTK_LABEL(p->sensores[i].status), st);
                definir_classe(p->sensores[i].status, cls);
            }
            char txt[96];
            snprintf(txt, sizeof(txt), "Conectado — %zu sensor(es)", p->qtd_sensores);
            gtk_label_set_text(GTK_LABEL(p->rot_status), txt);
            definir_classe(p->rot_status, "ok");
        }
    }

    g_free(ped->erro);
    free(ped->lista);
    free(ped->valores);
    g_free(ped);
    return G_SOURCE_REMOVE;
}

static gpointer thread_io(gpointer data) {
    Pedido *ped = data;
    consultar_daemon(ped);
    g_idle_add(ao_responder, ped);
    return NULL;
}

// dispara consulta assíncrona ao daemon em uma thread separada (thread E/S)
// impede que a comunicação via socket congele o GTK
static void iniciar_consulta(Painel *p) {
    if (p->encerrando || p->ocupado)
        return;

    Pedido *ped = g_new0(Pedido, 1);    // aloca memoria para a thread E/S
    ped->painel = p;
    ped->precisa_lista = !p->lista_carregada;

    p->ocupado = TRUE;                                  // flag que garante que só exista uma thread por vez
    gtk_widget_set_sensitive(p->btn_atualizar, FALSE);  // desabilita o botao atualizar enquanto a consulta está em andamento
    gtk_spinner_start(GTK_SPINNER(p->spinner));
    p->thread_ativa = g_thread_new("daemon_io", thread_io, ped); // inicia a thread E/S, responsável por conectar ao socket do daemon
}

static gboolean ao_tick(gpointer user_data) {
    iniciar_consulta(user_data);
    return G_SOURCE_CONTINUE;
}

static void ao_pausar(GtkToggleButton *botao, gpointer user_data) {
    Painel *p = user_data;
    if (gtk_toggle_button_get_active(botao)) {
        if (p->fonte_timer) {
            g_source_remove(p->fonte_timer);
            p->fonte_timer = 0;
        }
        gtk_button_set_label(GTK_BUTTON(botao), "Continuar");
        gtk_label_set_text(GTK_LABEL(p->rot_status), "Atualização pausada");
        definir_classe(p->rot_status, "aviso");
    } else {
        p->fonte_timer = g_timeout_add(INTERVALO_MS, ao_tick, p);
        gtk_button_set_label(GTK_BUTTON(botao), "Pausar");
        iniciar_consulta(p);
    }
}

static void ao_atualizar(GtkButton *botao, gpointer user_data) {
    (void)botao;
    iniciar_consulta(user_data);
}

static void ao_fechar(GtkWidget *janela, gpointer user_data) {
    (void)janela;
    Painel *p = user_data;
    p->encerrando = TRUE;
    if (p->fonte_timer) {
        g_source_remove(p->fonte_timer);
        p->fonte_timer = 0;
    }
}

static void ao_ativar(GtkApplication *app, gpointer user_data) {
    Painel *p = user_data;
    if (p->janela != NULL) {
        gtk_window_present(GTK_WINDOW(p->janela));
        return;
    }

    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css, CSS);
    gtk_style_context_add_provider_for_display(gdk_display_get_default(),
            GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    GtkWidget *janela = gtk_application_window_new(app);     // cria a janela principal, filha de GtkApplication
    p->janela = janela;
    gtk_window_set_title(GTK_WINDOW(janela), "Painel de Sensores");
    gtk_window_set_default_size(GTK_WINDOW(janela), 560, 440);
    g_signal_connect(janela, "destroy", G_CALLBACK(ao_fechar), p);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_top(vbox, 16);
    gtk_widget_set_margin_bottom(vbox, 16);
    gtk_widget_set_margin_start(vbox, 16);
    gtk_widget_set_margin_end(vbox, 16);

    /* Status do daemon */
    GtkWidget *linha_st = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    p->spinner = gtk_spinner_new();
    p->rot_status = gtk_label_new("Conectando ao daemon...");
    gtk_widget_set_halign(p->rot_status, GTK_ALIGN_START);
    gtk_widget_set_hexpand(p->rot_status, TRUE);
    gtk_label_set_wrap(GTK_LABEL(p->rot_status), TRUE);
    gtk_box_append(GTK_BOX(linha_st), p->spinner);
    gtk_box_append(GTK_BOX(linha_st), p->rot_status);
    gtk_box_append(GTK_BOX(vbox), linha_st);

    /* Controles */
    GtkWidget *linha_btn = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *pausar = gtk_toggle_button_new_with_label("Pausar");
    g_signal_connect(pausar, "toggled", G_CALLBACK(ao_pausar), p);
    p->btn_atualizar = gtk_button_new_with_label("Atualizar");
    g_signal_connect(p->btn_atualizar, "clicked", G_CALLBACK(ao_atualizar), p);
    gtk_box_append(GTK_BOX(linha_btn), pausar);
    gtk_box_append(GTK_BOX(linha_btn), p->btn_atualizar);
    gtk_box_append(GTK_BOX(vbox), linha_btn);

    /* Grade rolavel de sensores */
    p->scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(p->scroll, TRUE);
    gtk_widget_set_hexpand(p->scroll, TRUE);
    reconstruir_grade(p, NULL, 0);
    gtk_box_append(GTK_BOX(vbox), p->scroll);

    gtk_window_set_child(GTK_WINDOW(janela), vbox);
    gtk_window_present(GTK_WINDOW(janela)); // traz a janela criada para primeiro plano

    iniciar_consulta(p);
    p->fonte_timer = g_timeout_add(INTERVALO_MS, ao_tick, p);
}

int main(int argc, char *argv[]) {
    signal(SIGPIPE, SIG_IGN);

    Painel p = { 0 };
    GtkApplication *app = gtk_application_new("br.edu.ifsc.psl.sensores",
                                              G_APPLICATION_DEFAULT_FLAGS); // identificador que impede que sejam abertas varias instâncias de um mesmo processo
    g_signal_connect(app, "activate", G_CALLBACK(ao_ativar), &p); // atrela a inicialização à função ao_ativar 
    int status = g_application_run(G_APPLICATION(app), argc, argv); // inicia a aplicação

    /* Encerramento limpo: espera thread pendente e libera memoria */
    p.encerrando = TRUE;
    if (p.fonte_timer)
        g_source_remove(p.fonte_timer);
    if (p.thread_ativa)
        g_thread_join(p.thread_ativa);
    while (g_main_context_iteration(NULL, FALSE)) { }
    free(p.sensores);

    g_object_unref(app);    // libera a memoria que era usada pelo objeto
    return status;
}
