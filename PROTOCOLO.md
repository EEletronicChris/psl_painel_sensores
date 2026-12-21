# Protocolo — SensorHub

Este arquivo descreve o protocolo de comunicação entre o **daemon** (`sensorhubd`, em C) e a **interface GTK4**. As definições planejadas aqui serão/estão implementadas no arquivo de protoclo [`protocolo.h`](./comum/protocolo.h).


## 1. Transporte

- **Tipo de socket:** socket do domínio Unix, `SOCK_STREAM`;
- **Caminho padrão:** `$XDG_RUNTIME_DIR/sensor_hub.sock` (em geral /run/user/<UID>/sensor_hub.sock). Sem `XDG_RUNTIME_DIR`, usa `/tmp/sensor_hub.sock`;
- **Sobrescrita:** o caminho pode ser alterado pela variável de ambiente `SENSORHUB_SOCKET`;
- O *daemon* aceita vários clientes ao mesmo tempo; cada cliente tem a sua conexão e pode mandar comandos a qualquer momento.

## 2. Enquadramento

- **Modelo de troca:** pedido-resposta, sempre iniciado pelo cliente. O servidor nunca envia dados sem ter recebido um pedido (não há avisos assíncronos).
- **Início e fim da mensagem:** texto orientado a linhas terminadas em `\n`. O servidor aceita `\r\n` (descartando o `\r`), mas sempre responde apenas com `\n`. Linhas vazias são ignoradas sem resposta.
- **Codificação:** UTF-8 (comandos e identificadores restritos a ASCII).
- **Tamanho máximo:** 512 bytes por linha, incluindo o `\n`. Linhas maiores geram `ERRO 413 Linha maior que 512 bytes` e são descartadas integralmente até o próximo `\n`.
- **Separação de campos:** espaços (conforme exemplos de comandos e respostas), sendo o último campo (`label`) texto livre até o fim da linha (podendo conter espaços). *(Nota: a especificação também menciona `;` na tabela de regras).*
- **Comandos:** sempre em `MAIÚSCULAS`(o *daemon* diferencia maiúsculas e minúsculas).

### Identificadores, tipos e valores

- **Identificadores (`<id>`):** gramática `[a-z0-9_.-]{1,64}` no formato `<fonte>.<nome>[.<item>]` (ex.: `thermal.zone0`, `hwmon.coretemp.temp1`, `bat.bat0.capacity`). No `hwmon`, usa-se `hwmonN/name` com caracteres inválidos substituídos por `_` e sufixo `_2`, `_3` em caso de colisão.
- **Valores numéricos:** inteiros decimais com sinal (conversão de unidade feita pela interface):
  - `temp` (`mC`): milésimos de °C (ex.: `47000` = 47,0 °C).
  - `fan` (`rpm`): rotações por minuto (ex.: `2100`).
  - `volt` (`mV`): milivolts (ex.: `12000`).
  - `pct` (`pct`): porcentagem (ex.: `87`).
  - `power` (`uW`): microwatts (ex.: `8500000`).
  - `state` (`-`): token em minúsculas sem espaços (`charging`, `discharging`, `full`, `not_charging`, `unknown`).
- **Valor especial `na`:** indica que o sensor existe, mas a última leitura falhou ou está indisponível.

## 3. Respostas

Toda resposta inicia com uma linha de status:

| Forma | Significado |
|---|---|
| `OK [campos]` | sucesso |
| `OK <n> [ts_ms]` seguido de `<n>` linhas `ITEM ...` | sucesso com uma lista |
| `ERRO <código> <mensagem>` | falha; o código está na seção 5 |


**Avisos espontâneos**: nenhum. O daemon nunca envia mensagens sem solicitação prévia e as respostas chegam na mesma ordem dos pedidos. 


## 4. Comandos

| Comando | Argumentos | Resposta de sucesso | Erros possíveis |
|---|---|---|---|
| `HELLO` | — | `OK SENSORHUB 1` (identifica o servidor e a versão do protocolo) | `400`, `500`, `503` |
| `LIST` | — | `OK <n>` seguido de `n` linhas:<br>`SENSOR <id> <tipo> <unidade> <label...>` | `400`, `500`, `503` |
| `ALL` | — | `OK <n> <ts_ms>` seguido de `n` linhas:<br>`VAL <id> <valor>` (snapshot consistente via `CLOCK_REALTIME`) | `400`, `500`, `503` |
| `GET` | `<id>` | `OK <id> <valor> <ts_ms>` | `400`, `404`, `500`, `503` |
| `INTERVAL` | `[<ms>]` *(opcional, entre 100 e 60000)* | `OK <ms>` (consulta o período atual se sem argumento; altera globalmente se informado) | `400`, `422`, `500`, `503` |
| `QUIT` | — | `OK bye` (e encerra a conexão) | `400`, `500` |

## 5. Códigos de erro

| Código | Significado |
|---|---|
| `400` | Comando desconhecido ou sintaxe inválida |
| `404` | `id` de sensor inexistente |
| `413` | Linha maior que 512 bytes |
| `422` | Argumento fora do intervalo ou com formato inválido |
| `500` | Erro interno do daemon |
| `503` | Daemon sobrecarregado (limite de clientes atingido) ou encerrando |

## 6. Exemplo de sessão

```console
$ nc -U $XDG_RUNTIME_DIR/sensor_hub.sock
HELLO
OK SENSORHUB 1
LIST
OK 5
SENSOR thermal.zone0 temp mC acpitz
SENSOR hwmon.coretemp.temp1 temp mC Package id 0
SENSOR hwmon.nvme.temp1 temp mC Composite
SENSOR bat.bat0.capacity pct pct Capacidade da bateria
SENSOR bat.bat0.status state - Estado da bateria
ALL
OK 5 1796000000123
VAL thermal.zone0 45000
VAL hwmon.coretemp.temp1 47000
VAL hwmon.nvme.temp1 na
VAL bat.bat0.capacity 87
VAL bat.bat0.status charging
GET sensor.inexistente
ERR 404 sensor nao encontrado
FOO
ERR 400 comando desconhecido
QUIT
OK bye
```

## 7. Vários clientes

- **Limite de conexões:** o daemon aceita até **8 clientes simultâneos** (pode ser alterado em versões futuras). Conexões excedentes recebem `ERR 503 ocupado` e são fechadas imediatamente.
- **Visibilidade e estado compartilhado:**
  - Todos os clientes enxergam o mesmo conjunto de sensores descobertos (imutável até o daemon reiniciar) e leem valores de snapshots consistentes protegidos por *mutex* no daemon.
  - O comando `INTERVAL <ms>` altera o período de coleta das threads do daemon **globalmente**, afetando todos os clientes conectados.
- **Isolamento e concorrência:**
  - Cada cliente pode enviar pedidos sequenciais ou em *pipelining* (as respostas retornam na ordem exata dos pedidos naquela conexão).
  - Desconexões abruptas (`EPIPE`) ou clientes lentos (tratados com `SO_SNDTIMEO`) afetam apenas a conexão correspondente, sem derrubar o daemon ou impactar outros clientes.
  - No recebimento de `SIGTERM`, o daemon recusa novas conexões, encerra as threads, fecha todos os clientes ativos e remove o arquivo do socket.