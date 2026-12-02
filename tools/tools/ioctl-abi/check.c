/* SPDX-License-Identifier: BSD-2-Clause */

#include <sys/stat.h>
#include <sys/wait.h>

#include <ctype.h>
#include <err.h>
#include <errno.h>
#include <fts.h>
#include <getopt.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NITEMS(a) (sizeof(a) / sizeof((a)[0]))
#define NARCH 2

static const char *const arches[] = { "amd64", "i386" };
static const char *const targets[] = {
	"x86_64-unknown-freebsd", "i386-unknown-freebsd"
};
static const char *const prereqs[] = {
	"sys/types.h", "sys/ioccom.h", "sys/socket.h", "sys/time.h",
	"net/if.h", "net/ethernet.h", "netinet/in.h", "bitstring.h"
};
static const char *const system_links[] = {
	"_semaphore.h", "aio.h", "errno.h", "fcntl.h", "linker_set.h",
	"poll.h", "stdarg.h", "stdatomic.h", "stdint.h", "syslog.h",
	"ucontext.h"
};
static const char *const typed_macros[] = {
	"_IOR", "_IOW", "_IOWR", "_IOC_NEWTYPE"
};

struct strings {
	char **items;
	size_t count;
};

struct field {
	char *path;
	unsigned long offset;
	unsigned long size;
};

struct layout {
	bool valid;
	uint64_t command, size, alignment;
	struct field *fields;
	size_t nfields;
	struct strings pointers;
	char *error;
};

struct candidate {
	char *name;
	size_t line;
	struct layout layout[NARCH];
};

struct candidates {
	struct candidate *items;
	size_t count;
};

struct compiler {
	char **argv;
	size_t argc;
};

struct output {
	char *out, *err;
	bool ok;
};

static const char *root, *clang = "clang";
static struct strings headers, commands, includes, cflags;
static struct compiler compilers[NARCH];
static bool show_all, json;
static size_t total, complete, findings, unverified;
static bool *matched;

static void *
resize(void *ptr, size_t count, size_t size)
{
	if (count > SIZE_MAX / size)
		errx(1, "allocation too large");
	ptr = realloc(ptr, count * size);
	if (ptr == NULL)
		err(1, "realloc");
	return (ptr);
}

static char *
format(const char *fmt, ...)
{
	va_list ap;
	char *s;

	va_start(ap, fmt);
	if (vasprintf(&s, fmt, ap) < 0)
		err(1, "vasprintf");
	va_end(ap);
	return (s);
}

static void
push(struct strings *list, char *s)
{
	list->items = resize(list->items, list->count + 1, sizeof(*list->items));
	list->items[list->count++] = s;
}

static char *
read_stream(FILE *fp)
{
	char block[8192], *data;
	size_t n, length;
	FILE *stream;

	stream = open_memstream(&data, &length);
	if (stream == NULL)
		err(1, "open_memstream");
	while ((n = fread(block, 1, sizeof(block), fp)) != 0) {
		if (fwrite(block, 1, n, stream) != n)
			err(1, "write");
	}
	if (ferror(fp) || fclose(stream) != 0)
		err(1, "read");
	return (data);
}

static char *
read_header(const char *path)
{
	FILE *fp;
	char *data;

	fp = fopen(path, "r");
	if (fp == NULL)
		err(1, "%s", path);
	data = read_stream(fp);
	fclose(fp);
	return (data);
}

static bool
identifier(char c)
{
	return (isalnum((unsigned char)c) || c == '_');
}

static const char *
skip_space(const char *p)
{
	while (*p == ' ' || *p == '\t' || *p == '\v')
		p++;
	return (p);
}

/* Normalize comments and continued lines while keeping their line counts. */
static void
normalize(char *text)
{
	char *p;
	char quote = '\0';

	for (p = text; *p != '\0'; p++) {
		if (p[0] == '\\' && p[1] == '\n') {
			p[0] = ' ';
			p[1] = '\v';
			p++;
		} else if (quote != '\0') {
			if (*p == quote)
				quote = '\0';
			else if (*p == '\\' && p[1] != '\0')
				p++;
		} else if (*p == '\'' || *p == '"') {
			quote = *p;
		} else if (p[0] == '/' && p[1] == '*') {
			*p++ = ' ';
			*p = ' ';
			while (p[1] != '\0' && !(p[0] == '*' && p[1] == '/')) {
				if (*p != '\n')
					*p = ' ';
				p++;
			}
			if (p[1] == '\0')
				return;
			*p++ = ' ';
			*p = ' ';
		} else if (p[0] == '/' && p[1] == '/') {
			while (p[1] != '\0' && p[1] != '\n')
				*p++ = ' ';
			*p = ' ';
		}
	}
}

static struct candidate *
lookup(struct candidates *list, const char *name, size_t len)
{
	for (size_t i = 0; i < list->count; i++) {
		if (strlen(list->items[i].name) == len &&
		    memcmp(list->items[i].name, name, len) == 0)
			return (&list->items[i]);
	}
	return (NULL);
}

static void
discover_line(struct candidates *list, const char *p, size_t line)
{
	const char *name, *body;
	struct candidate *candidate;
	size_t len;

	p = skip_space(p);
	if (*p++ != '#')
		return;
	p = skip_space(p);
	if (strncmp(p, "define", 6) != 0 || skip_space(p + 6) == p + 6)
		return;
	name = skip_space(p + 6);
	p = name;
	while (identifier(*p))
		p++;
	len = p - name;
	body = skip_space(p);
	if (len == 0 || p == body)
		return;
	for (size_t i = 0; i < NITEMS(typed_macros); i++) {
		size_t macro_len = strlen(typed_macros[i]);
		if (strncmp(body, typed_macros[i], macro_len) != 0 ||
		    *skip_space(body + macro_len) != '(')
			continue;
		candidate = lookup(list, name, len);
		if (candidate == NULL) {
			list->items = resize(list->items, list->count + 1,
			    sizeof(*list->items));
			candidate = &list->items[list->count++];
			*candidate = (struct candidate){ 0 };
			candidate->name = strndup(name, len);
			if (candidate->name == NULL)
				err(1, "strndup");
		}
		candidate->line = line;
		return;
	}
}

static struct candidates
discover(char *text)
{
	struct candidates list = { 0 };
	char *next;
	size_t line = 1, start;

	normalize(text);
	while (*text != '\0') {
		start = line++;
		next = text;
		while (*next != '\0' && *next != '\n') {
			if (*next == '\v')
				line++;
			next++;
		}
		if (*next == '\n')
			*next++ = '\0';
		discover_line(&list, text, start);
		text = next;
	}
	return (list);
}

static struct output
compile_c(const struct compiler *cc, const char *source,
    const char *const *options, size_t noptions)
{
	FILE *input, *out, *error;
	char **argv;
	pid_t pid;
	int status;
	struct output result;

	argv = resize(NULL, cc->argc + noptions + 2, sizeof(*argv));
	memcpy(argv, cc->argv, cc->argc * sizeof(*argv));
	for (size_t i = 0; i < noptions; i++)
		argv[cc->argc + i] = (char *)options[i];
	argv[cc->argc + noptions] = "-";
	argv[cc->argc + noptions + 1] = NULL;
	input = tmpfile();
	out = tmpfile();
	error = tmpfile();
	if (input == NULL || out == NULL || error == NULL)
		err(1, "tmpfile");
	if (fputs(source, input) == EOF || fseek(input, 0, SEEK_SET) != 0)
		err(1, "writing Clang input");
	pid = fork();
	if (pid < 0)
		err(1, "fork");
	if (pid == 0) {
		if (dup2(fileno(input), STDIN_FILENO) < 0 ||
		    dup2(fileno(out), STDOUT_FILENO) < 0 ||
		    dup2(fileno(error), STDERR_FILENO) < 0)
			_exit(126);
		fclose(input);
		fclose(out);
		fclose(error);
		execvp(argv[0], argv);
		warn("%s", argv[0]);
		_exit(127);
	}
	while (waitpid(pid, &status, 0) < 0) {
		if (errno != EINTR)
			err(1, "waitpid");
	}
	rewind(out);
	rewind(error);
	result = (struct output){
		.out = read_stream(out), .err = read_stream(error),
		.ok = WIFEXITED(status) && WEXITSTATUS(status) == 0
	};
	if (WIFEXITED(status) && WEXITSTATUS(status) == 127)
		errx(1, "%s", result.err);
	fclose(input);
	fclose(out);
	fclose(error);
	free(argv);
	return (result);
}

static void
free_output(struct output result)
{
	free(result.out);
	free(result.err);
}

static char *
diagnostic(const char *text)
{
	const char *error, *end;
	size_t len = strlen(root);

	error = strstr(text, "error:");
	if (error != NULL) {
		while (error > text && error[-1] != '\n')
			error--;
		text = error;
	}
	if (*text == '\0')
		return (format("Clang failed"));
	if (strncmp(text, root, len) == 0 && text[len] == '/')
		text += len + 1;
	end = strchr(text, '\n');
	return (end == NULL ? format("%s", text) : format("%.*s",
	    (int)(end - text), text));
}

/* LLVM debug metadata records are one per line in textual IR. */
struct metadata {
	char **nodes;
	size_t count;
};

static const char *
property(const char *node, const char *key)
{
	size_t len = strlen(key);
	const char *p;

	for (p = node; (p = strstr(p, key)) != NULL; p += len) {
		if (p > node && (p[-1] == '(' ||
		    (p[-1] == ' ' && p - node > 1 && p[-2] == ',')) &&
		    p[len] == ':' && p[len + 1] == ' ')
			return (p + len + 2);
	}
	return (NULL);
}

static bool
tagged(const char *node, const char *tag)
{
	const char *p = property(node, "tag");
	size_t len = strlen(tag);

	return (p != NULL && strncmp(p, tag, len) == 0 &&
	    (p[len] == ',' || p[len] == ')'));
}

static unsigned long
number(const char *node, const char *key)
{
	const char *p = property(node, key);

	return (p == NULL ? 0 : strtoul(p, NULL, 10));
}

static const char *
resolve(const struct metadata *meta, const char *reference)
{
	unsigned long id;

	if (reference == NULL || *reference != '!' ||
	    !isdigit((unsigned char)reference[1]))
		return (NULL);
	id = strtoul(reference + 1, NULL, 10);
	return (id < meta->count ? meta->nodes[id] : NULL);
}

static void
walk_type(const struct metadata *meta, struct layout *layout, const char *node,
    const char *path, unsigned long offset)
{
	const char *elements, *member, *name, *end;
	unsigned long member_offset;
	size_t index = 0;
	char *child;

	while (node != NULL && strstr(node, "!DIDerivedType(") != NULL &&
	    !tagged(node, "DW_TAG_pointer_type"))
		node = resolve(meta, property(node, "baseType"));
	if (node == NULL)
		return;
	if (tagged(node, "DW_TAG_pointer_type")) {
		push(&layout->pointers, format("%s", path));
	} else if (tagged(node, "DW_TAG_array_type")) {
		child = format("%s[]", path);
		walk_type(meta, layout, resolve(meta, property(node, "baseType")),
		    child, offset);
		free(child);
	} else if (tagged(node, "DW_TAG_structure_type") ||
	    tagged(node, "DW_TAG_union_type")) {
		elements = resolve(meta, property(node, "elements"));
		if (elements == NULL)
			return;
		for (const char *p = elements + 1; (p = strchr(p, '!')) != NULL;
		    p++, index++) {
			member = resolve(meta, p);
			if (member == NULL || !tagged(member, "DW_TAG_member"))
				continue;
			name = property(member, "name");
			end = name != NULL && *name == '"' ? strchr(name + 1, '"') : NULL;
			child = end != NULL ?
			    format("%s.%.*s", path, (int)(end - name - 1), name + 1) :
			    format("%s.<anonymous %zu>", path, index);
			member_offset = offset + number(member, "offset");
			layout->fields = resize(layout->fields, layout->nfields + 1,
			    sizeof(*layout->fields));
			layout->fields[layout->nfields++] = (struct field){
				child, member_offset, number(member, "size")
			};
			walk_type(meta, layout, resolve(meta, property(member, "baseType")),
			    child, member_offset);
		}
	}
}

static int
compare_strings(const void *a, const void *b)
{
	return (strcmp(*(char *const *)a, *(char *const *)b));
}

static int
compare_fields(const void *a, const void *b)
{
	const struct field *left = a, *right = b;

	return (strcmp(left->path, right->path));
}

static void
parse_ir(char *ir, struct candidate **names, size_t count, unsigned int arch)
{
	struct metadata meta = { 0 };
	const char **holders;
	char *line, *rest = ir, *end;
	const char *global, *initializer, *type;
	struct layout *layout;
	unsigned long id;
	size_t index;

	holders = calloc(count, sizeof(*holders));
	if (holders == NULL)
		err(1, "calloc");
	while ((line = strsep(&rest, "\n")) != NULL) {
		if (*line == '!' && isdigit((unsigned char)line[1])) {
			id = strtoul(line + 1, &end, 10);
			if (strncmp(end, " = ", 3) != 0)
				continue;
			if (id >= meta.count) {
				meta.nodes = resize(meta.nodes, id + 1, sizeof(*meta.nodes));
				memset(meta.nodes + meta.count, 0,
				    (id + 1 - meta.count) * sizeof(*meta.nodes));
				meta.count = id + 1;
			}
			meta.nodes[id] = end + 3;
			global = strstr(end + 3, "!DIGlobalVariable(name: \"ioctl_abi_type_");
			if (global != NULL &&
			    sscanf(global, "!DIGlobalVariable(name: \"ioctl_abi_type_%zu", &index) == 1 &&
			    index < count)
				holders[index] = property(global, "type");
		} else if (sscanf(line, "@ioctl_abi_stats_%zu", &index) == 1 && index < count) {
			initializer = strstr(line, "constant [3 x i64] ");
			layout = &names[index]->layout[arch];
			if (initializer != NULL)
				layout->valid = sscanf(initializer,
				    "constant [3 x i64] [i64 %" SCNu64 ", i64 %" SCNu64 ", i64 %" SCNu64 "]",
				    &layout->command, &layout->size, &layout->alignment) == 3;
		}
	}
	for (index = 0; index < count; index++) {
		layout = &names[index]->layout[arch];
		type = resolve(&meta, holders[index]);
		if (type != NULL)
			type = resolve(&meta, property(type, "baseType"));
		if (!layout->valid || type == NULL) {
			layout->valid = false;
			layout->error = format("missing probe data in Clang output");
			continue;
		}
		walk_type(&meta, layout, type, "$", 0);
		if (layout->nfields > 1)
			qsort(layout->fields, layout->nfields, sizeof(*layout->fields),
			    compare_fields);
		if (layout->pointers.count > 1)
			qsort(layout->pointers.items, layout->pointers.count,
			    sizeof(*layout->pointers.items), compare_strings);
	}
	free(holders);
	free(meta.nodes);
}

static void
collect(const char *prefix, struct candidate **names, size_t count, unsigned int arch)
{
	static const char *const options[] = {
		"-S", "-emit-llvm", "-g", "-fstandalone-debug", "-o", "-"
	};
	char *source;
	size_t length, middle;
	FILE *fp;
	struct output result;

	fp = open_memstream(&source, &length);
	if (fp == NULL)
		err(1, "open_memstream");
	fputs(prefix, fp);
	for (size_t i = 0; i < count; i++)
		fprintf(fp, "enum { ioctl_abi_cmd_%zu = %s };\n", i, names[i]->name);
	for (size_t i = 0; i < NITEMS(typed_macros); i++) {
		fprintf(fp, "#undef %s\n#define %s(%s,t) (*(__typeof__(t) *)0)\n",
		    typed_macros[i], typed_macros[i],
		    strcmp(typed_macros[i], "_IOC_NEWTYPE") == 0 ? "cmd" : "g,n");
	}
	for (size_t i = 0; i < count; i++) {
		const char *name = names[i]->name;
		fprintf(fp, "__typeof__(%s) *ioctl_abi_type_%zu;\n"
		    "const unsigned long long ioctl_abi_stats_%zu[3] = { "
		    "ioctl_abi_cmd_%zu, sizeof(__typeof__(%s)), _Alignof(__typeof__(%s)) };\n",
		    name, i, i, i, name, name);
	}
	if (fclose(fp) != 0)
		err(1, "writing Clang probe");
	result = compile_c(&compilers[arch], source, options, NITEMS(options));
	free(source);
	if (result.ok) {
		parse_ir(result.out, names, count, arch);
	} else if (count == 1) {
		names[0]->layout[arch].error = diagnostic(result.err);
	} else {
		middle = count / 2;
		collect(prefix, names, middle, arch);
		collect(prefix, names + middle, count - middle, arch);
	}
	free_output(result);
}

static void
probe(const char *prefix, struct candidate **names, size_t count, unsigned int arch)
{
	static const char *const preprocess[] = { "-E", "-dM" };
	static const char *const syntax[] = { "-fsyntax-only" };
	struct output result;
	struct candidates active;
	struct candidate **available;
	size_t n = 0;

	result = compile_c(&compilers[arch], prefix, preprocess, NITEMS(preprocess));
	if (!result.ok) {
		for (size_t i = 0; i < count; i++)
			names[i]->layout[arch].error = diagnostic(result.err);
		free_output(result);
		return;
	}
	active = discover(result.out);
	free_output(result);
	available = resize(NULL, count, sizeof(*available));
	for (size_t i = 0; i < count; i++) {
		const char *name = names[i]->name;

		if (lookup(&active, name, strlen(name)) != NULL)
			available[n++] = names[i];
		else
			names[i]->layout[arch].error =
			    format("typed macro inactive under these compiler flags");
	}
	for (size_t i = 0; i < active.count; i++)
		free(active.items[i].name);
	free(active.items);
	if (n != 0) {
		result = compile_c(&compilers[arch], prefix, syntax, NITEMS(syntax));
		if (result.ok)
			collect(prefix, available, n, arch);
		else {
			for (size_t i = 0; i < n; i++)
				available[i]->layout[arch].error = diagnostic(result.err);
		}
		free_output(result);
	}
	free(available);
}

static bool
fields_differ(const struct layout *a, const struct layout *b)
{
	if (a->nfields != b->nfields)
		return (true);
	for (size_t i = 0; i < a->nfields; i++) {
		if (compare_fields(&a->fields[i], &b->fields[i]) != 0 ||
		    a->fields[i].offset != b->fields[i].offset ||
		    a->fields[i].size != b->fields[i].size)
			return (true);
	}
	return (false);
}

static void
json_string(const char *s)
{
	putchar('"');
	for (; *s != '\0'; s++) {
		unsigned char c = *s;

		if (c == '"' || c == '\\')
			printf("\\%c", c);
		else if (c < 0x20)
			printf("\\u%04x", (unsigned int)c);
		else
			putchar(c);
	}
	putchar('"');
}

static void
json_items(char *const *items, size_t count)
{
	putchar('[');
	for (size_t i = 0; i < count; i++) {
		if (i != 0)
			fputs(", ", stdout);
		json_string(items[i]);
	}
	putchar(']');
}

static void
json_layouts(const struct layout *layouts)
{
	bool comma = false;

	fputs(", \"layouts\": {", stdout);
	for (size_t i = 0; i < NARCH; i++) {
		const struct layout *l = &layouts[i];

		if (!l->valid)
			continue;
		printf("%s\"%s\": {\"command\": \"0x%08" PRIx64
		    "\", \"size\": %" PRIu64 ", \"alignment\": %" PRIu64 ", \"fields\": {",
		    comma ? ", " : "", arches[i], l->command, l->size, l->alignment);
		comma = true;
		for (size_t j = 0; j < l->nfields; j++) {
			if (j != 0)
				fputs(", ", stdout);
			json_string(l->fields[j].path);
			printf(": {\"offset_bits\": %lu, \"size_bits\": %lu}",
			    l->fields[j].offset, l->fields[j].size);
		}
		fputs("}, \"pointers\": ", stdout);
		json_items(l->pointers.items, l->pointers.count);
		putchar('}');
	}
	fputs("}, \"errors\": {", stdout);
	comma = false;
	for (size_t i = 0; i < NARCH; i++) {
		if (layouts[i].error == NULL)
			continue;
		printf("%s\"%s\": ", comma ? ", " : "", arches[i]);
		json_string(layouts[i].error);
		comma = true;
	}
	fputs("}}", stdout);
}

static void
print_candidate(const char *header, const struct candidate *c)
{
	const struct layout *a = &c->layout[0], *b = &c->layout[1];
	char *flags[6];
	size_t nflags = 0, rootlen = strlen(root);

	if (strncmp(header, root, rootlen) == 0 && header[rootlen] == '/')
		header += rootlen + 1;
	if (a->pointers.count != 0 || b->pointers.count != 0)
		flags[nflags++] = "pointer";
	if (a->valid && b->valid) {
		complete++;
		if (a->size != b->size)
			flags[nflags++] = "size";
		if (a->alignment != b->alignment)
			flags[nflags++] = "alignment";
		if (a->command != b->command)
			flags[nflags++] = "command";
		if (fields_differ(a, b))
			flags[nflags++] = "field layout";
	}
	if (nflags != 0)
		findings++;
	if (a->error != NULL || b->error != NULL) {
		unverified++;
		flags[nflags++] = "unverified";
	}
	if (json) {
		fputs(total == 0 ? "[\n  {\"header\": " : ",\n  {\"header\": ", stdout);
		json_string(header);
		printf(", \"line\": %zu, \"name\": ", c->line);
		json_string(c->name);
		fputs(", \"flags\": ", stdout);
		json_items(flags, nflags);
		json_layouts(c->layout);
	} else if (nflags != 0 || show_all) {
		printf("%s:%zu: %s [", header, c->line, c->name);
		if (nflags == 0)
			fputs("stable", stdout);
		for (size_t i = 0; i < nflags; i++)
			printf("%s%s", i == 0 ? "" : ", ", flags[i]);
		puts("]");
		for (size_t i = 0; i < NARCH; i++) {
			const struct layout *l = &c->layout[i];

			if (!l->valid)
				continue;
			printf("  %s: 0x%08" PRIx64 ", %" PRIu64 " bytes, alignment %" PRIu64,
			    arches[i], l->command, l->size, l->alignment);
			for (size_t j = 0; j < l->pointers.count; j++)
				printf("%s%s", j == 0 ? "; pointers: " : ", ", l->pointers.items[j]);
			putchar('\n');
		}
		for (size_t i = 0; i < NARCH; i++) {
			if (c->layout[i].error != NULL)
				printf("  %s: %s\n", arches[i], c->layout[i].error);
		}
	}
	total++;
}

static void
free_candidate(struct candidate *c)
{
	for (size_t i = 0; i < NARCH; i++) {
		struct layout *l = &c->layout[i];

		for (size_t j = 0; j < l->nfields; j++)
			free(l->fields[j].path);
		free(l->fields);
		for (size_t j = 0; j < l->pointers.count; j++)
			free(l->pointers.items[j]);
		free(l->pointers.items);
		free(l->error);
	}
	free(c->name);
}

static void
check_header(const char *path)
{
	char *text, *prefix;
	size_t length, n = 0;
	FILE *fp;
	struct candidates list;
	struct candidate **names;

	text = read_header(path);
	list = discover(text);
	free(text);
	if (list.count == 0)
		return;
	names = resize(NULL, list.count, sizeof(*names));
	for (size_t i = 0; i < list.count; i++) {
		bool selected = commands.count == 0;
		for (size_t j = 0; j < commands.count; j++) {
			if (strcmp(list.items[i].name, commands.items[j]) == 0)
				matched[j] = selected = true;
		}
		if (selected)
			names[n++] = &list.items[i];
	}
	if (n != 0) {
		if (strpbrk(path, "\"\r\n") != NULL)
			errx(1, "unsupported character in header path: %s", path);
		fp = open_memstream(&prefix, &length);
		if (fp == NULL)
			err(1, "open_memstream");
		for (size_t i = 0; i < NITEMS(prereqs); i++)
			fprintf(fp, "#include <%s>\n", prereqs[i]);
		for (size_t i = 0; i < includes.count; i++)
			fprintf(fp, "#include <%s>\n", includes.items[i]);
		fprintf(fp, "#include \"%s\"\n", path);
		if (fclose(fp) != 0)
			err(1, "writing includes");
		for (size_t i = 0; i < NARCH; i++)
			probe(prefix, names, n, i);
		for (size_t i = 0; i < n; i++)
			print_candidate(path, names[i]);
		free(prefix);
	}
	for (size_t i = 0; i < list.count; i++)
		free_candidate(&list.items[i]);
	free(list.items);
	free(names);
}

static char tempdir[] = "/tmp/freebsd-ioctl-abi.XXXXXXXX";
static struct strings temporary_paths;

static void
cleanup(void)
{
	for (size_t i = temporary_paths.count; i > 0; i--) {
		char *path = temporary_paths.items[i - 1];

		if (unlink(path) != 0)
			rmdir(path);
		free(path);
	}
	free(temporary_paths.items);
	rmdir(tempdir);
}

static void
stage_link(char *path, char *target)
{
	if (symlink(target, path) != 0)
		err(1, "%s", path);
	push(&temporary_paths, path);
	free(target);
}

static void
setup_compilers(void)
{
	char *dir;
	struct strings args;

	if (mkdtemp(tempdir) == NULL)
		err(1, "mkdtemp");
	if (atexit(cleanup) != 0)
		errx(1, "atexit failed");
	for (size_t i = 0; i < NARCH; i++) {
		dir = format("%s/%s", tempdir, arches[i]);
		if (mkdir(dir, 0700) != 0)
			err(1, "%s", dir);
		push(&temporary_paths, dir);
		stage_link(format("%s/machine", dir), format("%s/sys/%s/include", root, arches[i]));
		stage_link(format("%s/x86", dir), format("%s/sys/x86/include", root));
		for (size_t j = 0; j < NITEMS(system_links); j++)
			stage_link(format("%s/%s", dir, system_links[j]),
			    format("%s/sys/sys/%s", root, system_links[j]));
		stage_link(format("%s/float.h", dir), format("machine/float.h"));
		stage_link(format("%s/floatingpoint.h", dir), format("machine/floatingpoint.h"));
		args = (struct strings){ 0 };
		push(&args, (char *)clang);
		push(&args, "-target");
		push(&args, (char *)targets[i]);
		push(&args, "-nostdinc");
		push(&args, "-I");
		push(&args, dir);
		push(&args, "-I");
		push(&args, format("%s/sys", root));
		push(&args, "-I");
		push(&args, format("%s/include", root));
		push(&args, "-x");
		push(&args, "c");
		for (size_t j = 0; j < cflags.count; j++)
			push(&args, cflags.items[j]);
		compilers[i] = (struct compiler){ args.items, args.count };
	}
}

static int
compare_entries(const FTSENT **a, const FTSENT **b)
{
	return (strcmp((*a)->fts_name, (*b)->fts_name));
}

static void
check_tree(void)
{
	char *paths[] = { format("%s/include", root), format("%s/sys", root), NULL };
	FTS *tree;
	FTSENT *entry;
	size_t len;

	tree = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, compare_entries);
	if (tree == NULL)
		err(1, "fts_open");
	for (;;) {
		errno = 0;
		entry = fts_read(tree);
		if (entry == NULL)
			break;
		if (entry->fts_info == FTS_DNR || entry->fts_info == FTS_ERR ||
		    entry->fts_info == FTS_NS) {
			errno = entry->fts_errno;
			err(1, "%s", entry->fts_path);
		}
		len = strlen(entry->fts_name);
		if (entry->fts_info == FTS_F && len > 2 &&
		    strcmp(entry->fts_name + len - 2, ".h") == 0)
			check_header(entry->fts_path);
	}
	if (errno != 0)
		err(1, "fts_read");
	fts_close(tree);
	free(paths[0]);
	free(paths[1]);
}

static void
usage(FILE *fp)
{
	fputs("usage: check [--src DIR] [--clang PATH] [--header HEADER] ...\n"
	    "             [--command NAME] ... [--include HEADER] ...\n"
	    "             [--cflag=FLAG] ... [--all] [--json]\n"
	    "Audit FreeBSD ioctl payloads on amd64 and i386.\n", fp);
}

int
main(int argc, char **argv)
{
	static const struct option options[] = {
		{ "src", required_argument, NULL, 's' },
		{ "clang", required_argument, NULL, 'c' },
		{ "header", required_argument, NULL, 'H' },
		{ "command", required_argument, NULL, 'C' },
		{ "include", required_argument, NULL, 'I' },
		{ "cflag", required_argument, NULL, 'F' },
		{ "all", no_argument, NULL, 'a' },
		{ "json", no_argument, NULL, 'j' },
		{ "help", no_argument, NULL, 'h' },
		{ NULL, 0, NULL, 0 }
	};
	const char *src = ".";
	char *path, *resolved;
	int option;

	while ((option = getopt_long(argc, argv, "", options, NULL)) != -1) {
		switch (option) {
		case 's': src = optarg; break;
		case 'c': clang = optarg; break;
		case 'H': push(&headers, optarg); break;
		case 'C': push(&commands, optarg); break;
		case 'I': push(&includes, optarg); break;
		case 'F': push(&cflags, optarg); break;
		case 'a': show_all = true; break;
		case 'j': json = true; break;
		case 'h': usage(stdout); return (0);
		default: usage(stderr); return (2);
		}
	}
	if (optind != argc) {
		usage(stderr);
		return (2);
	}
	root = realpath(src, NULL);
	if (root == NULL)
		err(1, "%s", src);
	path = format("%s/sys/sys/ioccom.h", root);
	if (access(path, R_OK) != 0)
		errx(1, "%s is missing sys/sys/ioccom.h (use --src)", root);
	free(path);
	if (commands.count != 0) {
		matched = calloc(commands.count, sizeof(*matched));
		if (matched == NULL)
			err(1, "calloc");
	}
	setup_compilers();
	if (headers.count == 0)
		check_tree();
	else {
		for (size_t i = 0; i < headers.count; i++) {
			path = *headers.items[i] == '/' ? format("%s", headers.items[i]) :
			    format("%s/%s", root, headers.items[i]);
			resolved = realpath(path, NULL);
			if (resolved == NULL)
				err(1, "%s", path);
			free(path);
			headers.items[i] = resolved;
		}
		qsort(headers.items, headers.count, sizeof(*headers.items), compare_strings);
		for (size_t i = 0; i < headers.count; i++) {
			if (i == 0 || strcmp(headers.items[i - 1], headers.items[i]) != 0)
				check_header(headers.items[i]);
		}
		for (size_t i = 0; i < headers.count; i++)
			free(headers.items[i]);
	}
	if (total == 0)
		errx(1, "no matching typed ioctl definitions");
	if (json)
		puts("\n]");
	else
		printf("%zu candidates, %zu checked on both ABIs, %zu with ABI findings, "
		    "%zu unverified\n", total, complete, findings, unverified);
	for (size_t i = 0; i < commands.count; i++) {
		if (!matched[i])
			errx(1, "no typed definitions for %s", commands.items[i]);
	}
	if (fflush(stdout) == EOF)
		err(1, "writing report");
	return (0);
}
