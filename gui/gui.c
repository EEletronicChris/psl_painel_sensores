#include <stdio.h>
#include <gtk/gtk.h>

// gcc -Wall -Wextra -o painel_sensores painel_sensores.c $(pkg-config --cflags --libs gtk4)

// define uma classe "cabecalho" para aplicar o estilo
static const char *CSS =
    "label.cabecalho { font-weight: bold; }\n";

static void adicionar_linha(GtkWidget *grade, int lin,
                            const char *sensor,
                            const char *medicao,
                            const char *status,
                            gboolean cabecalho) {
    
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
}

static void ao_ativar(GtkApplication *app, gpointer user_data) {
    (void)user_data;

    GtkCssProvider *css = gtk_css_provider_new();

    gtk_css_provider_load_from_string(css, CSS);

    gtk_style_context_add_provider_for_display(gdk_display_get_default(),
            GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

    g_object_unref(css);

    GtkWidget *janela = gtk_application_window_new(app);     // cria a janela principal, filha de GtkApplication
    gtk_window_set_title(GTK_WINDOW(janela), "Painel de Sensores");
    gtk_window_set_default_size(GTK_WINDOW(janela), 420, -1);

    GtkWidget *grade = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grade), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grade), 24);
    gtk_widget_set_margin_top(grade, 16);
    gtk_widget_set_margin_bottom(grade, 16);
    gtk_widget_set_margin_start(grade, 16);
    gtk_widget_set_margin_end(grade, 16);

    // Cabecalho
    adicionar_linha(grade, 0, "Sensor", "Medição", "Estado / Limite", TRUE);

    // Sensores thermal
    adicionar_linha(grade, 1, "Thermal - CPU (x86_pkg_temp)", "63.0 °C", "Normal", FALSE);
    adicionar_linha(grade, 2, "Thermal - Wi-Fi (iwlwifi)",    "42.0 °C", "Normal", FALSE);

    // Sensores hwmon 
    adicionar_linha(grade, 3, "HWMON - CPU (Package id 0)",   "58.0 °C",  "Crítico: 100.0 °C", FALSE);
    adicionar_linha(grade, 4, "HWMON - SSD NVMe",             "40.8 °C",  "Crítico: 94.8 °C",  FALSE);
    adicionar_linha(grade, 5, "HWMON - Ventoinha (fan1)",     "3400 RPM", "Ativa",             FALSE);

    // Sensores bateria
    adicionar_linha(grade, 6, "Bateria - Carga (BAT1)",       "43 %",     "Descarregando",     FALSE);
    adicionar_linha(grade, 7, "Bateria - Tensão (BAT1)",      "14.38 V",  "1.40 A",            FALSE);

    gtk_window_set_child(GTK_WINDOW(janela), grade);
    gtk_window_present(GTK_WINDOW(janela)); // traz a janela criada para primeiro plano
}

int main(int argc, char *argv[]) {
    GtkApplication *app = gtk_application_new("br.edu.ifsc.psl.sensores",
                                              G_APPLICATION_DEFAULT_FLAGS); // identificador que impede que sejam abertas varias instâncias de um mesmo processo
    g_signal_connect(app, "activate", G_CALLBACK(ao_ativar), NULL); // atrela a inicialização à função ao_ativar 
    int status = g_application_run(G_APPLICATION(app), argc, argv); // inicia a aplicação
    g_object_unref(app);    // libera a memoria que era usada pelo objeto
    return status;
}
