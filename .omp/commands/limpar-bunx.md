---
description: Limpa node_modules/package.json/bun.lock que o bun x deixa em /data no PS5
---

Limpe no PS5 o lixo que `bun x` deixa em `/data` (bug do spawn que ignora `cwd`).

1. Endereço do console: use `$PS5_HOST`. Se não estiver definido, pergunte ao usuário. Não chute o IP.
2. Na raiz do repositório, rode `tools/ps5-clean-bunx-data.sh --dry-run` com `PS5_HOST` definido e mostre o que existe.
3. Se algum caminho estiver `true`, rode `tools/ps5-clean-bunx-data.sh` sem `--dry-run`.
4. Confirme que a linha `depois:` mostra os quatro caminhos como `false` e informe o conteúdo do `package.json` removido.

O script apaga só `/data/node_modules`, `/data/package.json`, `/data/bun.lock` e `/data/bun.lockb`. Não apague mais nada em `/data` nem fora dele (regras do `CLAUDE.md`). Se SSH/SFTP falhar, pare e relate o erro.
