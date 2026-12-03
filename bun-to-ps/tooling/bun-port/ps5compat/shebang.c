/* PS5Term - ps5compat "#!" scripts that run in bun.elf. GPL-3.0-or-later.
 *
 * No node exists on the PS5, and Bun's node→bun link dir cannot exist on /data, so a script
 * whose interpreter is node runs in bun as well. Only the first word after the interpreter is
 * passed on, and only for bun: node flags have no bun meaning and are dropped. */
#include <stdlib.h>
#include <string.h>

#include "ps5compat.h"

enum Interpreter
{
    NOT_BUN,
    BUN,
    NODE,
};

static enum Interpreter interpreter_kind(const char *word, size_t length)
{
    const char *base = word;
    for (size_t i = 0; i < length; i++)
        if (word[i] == '/')
            base = word + i + 1;
    size_t base_length = length - (size_t)(base - word);
    if ((base_length == 3 && !memcmp(base, "bun", 3)) ||
        (base_length == 7 && !memcmp(base, "bun.elf", 7)))
        return BUN;
    if (base_length == 4 && !memcmp(base, "node", 4))
        return NODE;
    return NOT_BUN;
}

int ps5compat_shebang_bun(const void *bytes_in, size_t size, char **extra)
{
    const char *bytes = bytes_in;
    *extra = NULL;
    if (!bytes || size < 2 || memcmp(bytes, "#!", 2))
        return 0;
    size_t end = 2;
    while (end < size && end < 512 && bytes[end] != '\n')
        end++;
    const char *line = bytes + 2;
    size_t length = end - 2;
    const char *words[4];
    size_t lengths[4];
    int count = 0;
    for (size_t i = 0; i < length && count < 4;)
    {
        while (i < length && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r'))
            i++;
        if (i == length)
            break;
        words[count] = line + i;
        while (i < length && line[i] != ' ' && line[i] != '\t' && line[i] != '\r')
            i++;
        lengths[count] = (size_t)(line + i - words[count]);
        count++;
    }
    if (count == 0)
        return 0;
    int next = 1;
    enum Interpreter kind;
    if (lengths[0] >= 3 && !memcmp(words[0] + lengths[0] - 3, "env", 3) &&
        (lengths[0] == 3 || words[0][lengths[0] - 4] == '/'))
    {
        if (next < count && lengths[next] == 2 && !memcmp(words[next], "-S", 2))
            next++;
        if (next >= count)
            return 0;
        kind = interpreter_kind(words[next], lengths[next]);
        if (kind == NOT_BUN)
            return 0;
        next++;
    }
    else
    {
        kind = interpreter_kind(words[0], lengths[0]);
        if (kind == NOT_BUN)
            return 0;
    }
    if (kind == NODE)
        return 1;
    if (next < count)
    {
        *extra = strndup(words[next], lengths[next]);
        if (!*extra)
            return -1;
    }
    return 1;
}
