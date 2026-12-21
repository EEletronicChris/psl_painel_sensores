# Projeto SensorHub

O **SensorHub** é um painel de monitoramento de sensores, para ambiente Linux, composto por um *daemon* em C que coleta métricas de hardware em segundo plano, executando como serviço do `systemd`, e uma interface gráfica em GTK4 para visualização em tempo real.

**Integrantes:** Brayan da Silveira, Bruno Camargo, Christopher Costa

---

## Visão geral da arquitetura

- **Coleta e estado compartilhado (`daemon/sensors.*`):** descobre dinamicamente sensores em `/sys/class/thermal/thermal_zone*`, `/sys/class/hwmon/hwmon*` e `/sys/class/power_supply/BAT*` na inicialização (tolerando sensores ausentes em máquinas virtuais). Uma *thread* coletora atualiza periodicamente o estado protegido por `pthread_mutex_t`, expondo *snapshots* consistentes e período configurável (`100` a `60000` ms, padrão `1000` ms).
- **Servidor e protocolo (`daemon/main.c`, `daemon/comandos.*`):** escuta em um *socket* Unix (`SOCK_STREAM`) com uma *thread* por cliente (até 8 clientes simultâneos), controle de instância única, descarte seguro de linhas maiores que 512 bytes (`413`) e encerramento limpo via `SIGTERM`/`SIGINT` usando `ppoll()` e `pthread_sigmask()`.
- **Interface gráfica (`gui/gui.c`):** aplicação GTK4 (*Painel de Sensores*) que se comunica com o *daemon* em uma *thread* de E/S dedicada (`GThread`) e atualiza a tela pelo laço principal (`g_idle_add`), evitando travamentos da interface. Exibe medições formatadas (°C, RPM, V, %, W, Wh e estado da bateria), indicadores de estado e controles de pausa e atualização manual.

---

## Estrutura do projeto

| Caminho | Conteúdo |
|---|---|
| `CMakeLists.txt` | Configuração de compilação dos alvos `sensorhub` e `sensorhub-gui` |
| `daemon/` | *Backend* em C: `main.c` (*socket* Unix e *threads* de cliente), `sensors.h`/`sensors.c` (coleta em `/sys` e *snapshots*) e `comandos.h`/`comandos.c` (interpretador do protocolo) |
| `gui/` | `gui.c`: interface gráfica em GTK4 |
| `comum/` | `protocolo.h`/`protocolo.c`: constantes, códigos de erro e resolução do caminho do *socket* compartilhados entre *daemon* e GUI |
| `systemd/` | Arquivo de unidade de usuário (`sensorhub.service`) para o `systemd` |
| `PROTOCOLO.md` | Especificação completa das mensagens trocadas entre interface e *daemon* |

---

## Dependências

O *daemon* (`sensorhub`) depende apenas da `libc` e de `pthreads`. A interface gráfica (`sensorhub-gui`) requer `GTK4` e `pkg-config`.

### Ubuntu / Debian

```bash
sudo apt update
sudo apt install -y build-essential cmake pkg-config libgtk-4-dev netcat-openbsd
```

### Fedora Silverblue (dentro do *toolbox*)

```bash
toolbox enter
sudo dnf install -y gcc cmake pkgconf-pkg-config gtk4-devel nmap-ncat
```

---

## Compilação

Para compilar tanto o *daemon* como o *cliente* de forma automática, execute o seguinte script:

```bash
./build.sh
```

Para compilar passo a passo, realize as instruções abaixo:

Na raiz do projeto, configure e compile usando o CMake:

```bash
cmake -S . -B build
cmake --build build -j$(nproc)
```

Os executáveis gerados ficarão em:

- `build/sensorhub` (*daemon*)
- `build/sensorhub-gui` (interface GTK4)

Para compilar apenas o *daemon* ou apenas a interface:

```bash
cmake --build build --target sensorhub
cmake --build build --target sensorhub-gui
```

---

## Instalação

Para instalar o *daemon* como um serviço em `systemd`, execute:

```bash
./install.sh    OBS: implementar
```
---

## Uso

Com o *daemon* instalado e rodando, basta executar a interface gráfica através do comando:

```bash
./build/sensorhub-gui
```

---

## Desinstalar

Para desinstalar o serviço, execute:

```bash
./uninstall.sh          OBS: implementar
```







Num terminal **fora** do toolbox (o toolbox não tem `systemd`):

```bash
$ systemctl --user daemon-reload
$ systemctl --user start projetod
$ systemctl --user status projetod
$ journalctl --user -u projetod
```

Teste rápido do protocolo:

```bash
$ nc -U $XDG_RUNTIME_DIR/sensorhub.sock
HELLO
OK SENSORHUB 1
```

A interface: `projeto-gui` (ou `gui/projeto-gui`).

## Código de terceiros

<!-- TODO: cite aqui exemplos, trechos e bibliotecas usados. -->
