---
trigger: always_on
---

# Acesso ao console: klogsrv e shsrv

Para ver o estado do PS5 ou depurar um payload, usar o [klogsrv](https://github.com/ps5-payload-dev/klogsrv) e o [shsrv](https://github.com/ps5-payload-dev/shsrv) que já estão no console. FTP, SSH e um shell inventado não substituem esses dois. As regras de segurança do console continuam valendo por cima desta.

Endereço: `$PS5_HOST`, o mesmo do deploy. Se não estiver definido, perguntar. Não chutar IP e não recarregar os ELF pela porta 9021 sem pedido explícito nesta mensagem.

| Serviço | Porta | O que entrega |
| --- | --- | --- |
| klogsrv | TCP 3232 | fluxo ao vivo de `/dev/klog` |
| shsrv | TCP 2323 | shell no estilo telnet (`ps`, `ls`, `stat`, `kill`, …) |

## klogsrv — log do kernel

Conectar antes de reproduzir o problema. O fluxo começa no instante da conexão; não há histórico anterior. Encerrar com timeout.

```bash
timeout 8 nc "$PS5_HOST" 3232
```

Neste log estão `fatal signal`, `PS5 crash:`, `BUDGET_FD_FILE` e o PID do payload.

## shsrv — processos e arquivos

Primeiro confirmar que `klogsrv.elf` e `shsrv.elf` aparecem em `ps`. Se um dos dois não responder, parar e avisar.

No harness de desenvolvimento, a partir de `bun-to-ps/`:

```bash
PS5_HOST="$PS5_HOST" python3 -m tools.dev.ps5_bun_console shell 'ps'
```

Um comando avulso, e a conexão fecha:

```bash
printf 'ps\r\n' | nc -w 4 "$PS5_HOST" 2323
```

Leitura livre: `ps`, `ls`, `stat`, `pwd`, `procstat`, `df`, `sum`. `kill` só no PID que esta sessão iniciou, e só se for payload nosso. Sem `mount`, `umount`, `mknod`, `sysctl -w` ou `rm` fora de `/data/ps5term-dev/`.
