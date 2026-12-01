# PROTOCOLO.md — Painel de Sensores

Este arquivo descreve o protocolo de comunicação entre o **daemon** (`psensoresd`, em C) e a **interface GTK4**.

**Versão do protocolo:** 1 (alpha)

---

## 1. Visão geral

- Transporte: socket do domínio Unix, `SOCK_STREAM`.
- Caminho padrão: `/run/painel-sensores/painel.sock`.
- O caminho pode ser sobrescrito pela variável de ambiente `PAINEL_SOCKET`.
- Modelo: **pedido - resposta**, iniciado sempre pelo cliente. O servidor
  nunca envia nada sem ter recebido um pedido.
- Texto em linhas: cada mensagem é uma linha terminada em `\n`.
  O servidor aceita `\r\n` (o `\r` é descartado), mas sempre responde com `\n`.
- Respostas de uma conexão chegam na mesma ordem dos pedidos.

## 2. Formato das linhas

| Regra | Valor |
|---|---|
| Codificação | UTF-8 (identificadores e comandos só em ASCII) |
| Tamanho máximo de uma linha | 512 bytes, incluindo o `\n` |
| Separador de campos | ponto e vírgula **;** |
| Comandos | MAIÚSCULAS, sensíveis a maiúsculas/minúsculas |
| Último campo (`label`) | texto livre até o fim da linha (pode ter espaços) |

### Identificadores de sensor (`id`)

- Gramática: `[a-z0-9_.-]{1,64}`.
- Formato: `<fonte>.<nome>[.<item>]`, por exemplo:
  - `thermal.zone0`
  - `hwmon.coretemp.temp1`
  - `bat.bat0.capacity`
- Em `hwmon` usar o conteúdo de `hwmonN/name` (e não o número `N`, que pode
  mudar entre boots). Caracteres fora da gramática viram `_`. Se houver
  colisão, acrescentar `_2`, `_3`…

### Tipos, unidades e valores

Todos os valores numéricos são **inteiros decimais** com sinal. A conversão
para a unidade de exibição é feita pela interface.

| `tipo` | `unidade` | Origem típica | Exemplo |
|---|---|---|---|
| `temp` | `mC` (milésimos de °C) | `thermal_zone*/temp`, `hwmon*/temp*_input` | `47000` = 47,0 °C |
| `fan` | `rpm` | `hwmon*/fan*_input` | `2100` |
| `volt` | `mV` | `hwmon*/in*_input` | `12000` |
| `pct` | `pct` | `power_supply/BAT*/capacity` | `87` |
| `power` | `uW` | `power_supply/BAT*/power_now` | `8500000` |
| `state` | `-` | `power_supply/BAT*/status` | `charging` |

Valores especiais:

- `na`: o sensor existe, mas a última leitura falhou ou o valor não está
  disponível.
- Para `tipo=state`, o valor é um token em minúsculas e sem espaços:
  `charging`, `discharging`, `full`, `not_charging`, `unknown`.

## 3. Respostas

Toda resposta começa com uma linha de status:

```
OK [campos...]
ERR <codigo> <mensagem>
```

- Respostas de várias linhas informam a quantidade de linhas seguintes na
  linha `OK` (por exemplo `OK 5`), então o cliente sabe exatamente quantas
  linhas ler. Não existe linha terminadora.
- Em `ERR`, `<mensagem>` é texto livre para humanos; o cliente decide pelo
  `<codigo>`.

### Códigos de erro

| Código | Significado |
|---|---|
| `400` | Comando desconhecido ou sintaxe inválida |
| `404` | `id` de sensor inexistente |
| `413` | Linha maior que 512 bytes (a linha é descartada inteira) |
| `422` | Argumento fora do intervalo ou com formato inválido |
| `500` | Erro interno do daemon |
| `503` | Daemon sobrecarregado ou encerrando (ver seção 6) |

## 4. Comandos

### `HELLO`

Identifica o servidor e a versão do protocolo. A interface deve chamá-lo
logo depois de conectar.

```
→ HELLO
← OK PSENSORES 1
```

Se a versão principal for diferente da esperada, o cliente deve avisar o
usuário e encerrar.

### `LIST`

Lista os sensores descobertos (metadados estáticos). Chamar uma vez após
conectar; o conjunto só muda se o daemon for reiniciado.

```
→ LIST
← OK <n>
← SENSOR <id> <tipo> <unidade> <label...>     (n linhas)
```

### `ALL`

Devolve o valor atual de todos os sensores, na mesma ordem do `LIST`.
É o comando de polling da interface.

```
→ ALL
← OK <n> <ts_ms>
← VAL <id> <valor>                            (n linhas)
```

`ts_ms` é o instante do snapshot, em milissegundos (`CLOCK_REALTIME`). Todas as linhas `VAL` vêm do mesmo snapshot, copiado de forma consistente sob o mutex do daemon.

### `GET <id>`

Valor atual de um único sensor.

```
→ GET bat.bat0.capacity
← OK bat.bat0.capacity 87 <ts_ms>
```

Erros: `404` se o `id` não existir.

### `INTERVAL [<ms>]`

Sem argumento, consulta o período de coleta das threads do daemon. Com
argumento, altera o período para todos os clientes.

```
→ INTERVAL
← OK 1000
→ INTERVAL 500
← OK 500
```

Intervalo válido: 100 a 60000 ms. Fora disso: `ERR 422`.

### `QUIT`

O servidor responde e fecha a conexão.

```
→ QUIT
← OK bye
```

## 5. Exemplo de sessão completa

```
$ nc -U /run/painel-sensores/painel.sock
HELLO
OK PSENSORES 1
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

## 6. Conexões, limites e robustez

- O daemon aceita até **8 clientes simultâneos** (pode mudar em versões futuras). Acima disso, responde
  `ERR 503 ocupado` e fecha a conexão.
- Um pedido por vez por conexão é o uso normal. O cliente **pode** enviar
  vários pedidos seguidos (pipelining); as respostas voltam em ordem.
- Linha longa demais: o servidor descarta até o próximo `\n`, responde
  `ERR 413` e continua a conexão.
- Linha vazia: ignorada, sem resposta.
- Cliente que desconecta no meio de uma resposta: o servidor deve tratar
  `EPIPE` (ignorar `SIGPIPE` ou usar `MSG_NOSIGNAL`) e apenas fechar aquela
  conexão, sem afetar as demais.
- Escrita e leitura devem tratar *short read/write* (laço até completar) e
  `EINTR`. Usar `SO_SNDTIMEO` para que um cliente lento não prenda a thread.
- No `SIGTERM`, o daemon para de aceitar conexões, encerra as threads,
  fecha os clientes e remove o arquivo do socket.
- Uma leitura de sensor com falha nunca derruba o daemon: o valor vira `na`.

## 7. Responsabilidades por lado

| Componente | O que garante |
|---|---|
| Daemon | Responder conforme este documento, snapshots consistentes, limites da seção 6 |
| Interface | Nunca bloquear a janela (E/S em thread própria), tratar `ERR`, `na` e desconexão com reconexão automática |
