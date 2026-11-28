#include "brkfs.h"
#include "commands.h"
#include "common.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdnoreturn.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct ln_args {
	const char *target;
	const char *linkpath;
	const char *image;
	bool symbolic;
	bool have_uid;
	bool have_gid;
	uint32_t owner_uid;
	uint32_t owner_gid;
	int imgfd;
};

static noreturn void print_help(int exit_code)
{
	fprintf(stderr,
		"Usage: %s [-s] <target> <linkpath> <image>\n\n"
		"Create a symbolic link inside a brkfs image.\n\n"
		"Only symbolic links are supported; -s is required so that a\n"
		"hard-link request is never silently turned into a symlink.\n\n"
		"Options:\n"
		"  -s, --symbolic    Create a symbolic link\n"
		"      --uid <uid>   Owner uid stamped on the new inode (default 0)\n"
		"      --gid <gid>   Owner gid stamped on the new inode (default 0)\n"
		"      --help        Show this help and exit\n",
		get_prog_name());
	exit(exit_code);
}

static void parse_args(struct ln_args *a, int argc, char *argv[])
{
	a->target = NULL;
	a->linkpath = NULL;
	a->image = NULL;
	a->symbolic = false;
	a->have_uid = false;
	a->have_gid = false;
	a->imgfd = -1;

	if (argc < 2)
		print_help(EXIT_FAILURE);

	int i = 1;
	for (; i < argc; i++) {
		if (argv[i][0] != '-')
			break;
		if (!strcmp(argv[i], "--help"))
			print_help(EXIT_SUCCESS);
		if (!strcmp(argv[i], "-s") || !strcmp(argv[i], "--symbolic")) {
			a->symbolic = true;
			continue;
		}
		if (!strcmp(argv[i], "--uid")) {
			if (i + 1 >= argc)
				die_arg("missing uid for --uid");
			a->owner_uid = parse_u32_arg(argv[++i], "owner uid");
			a->have_uid = true;
			continue;
		}
		if (!strcmp(argv[i], "--gid")) {
			if (i + 1 >= argc)
				die_arg("missing gid for --gid");
			a->owner_gid = parse_u32_arg(argv[++i], "owner gid");
			a->have_gid = true;
			continue;
		}
		die_arg("unknown option: %s", argv[i]);
	}

	if (argc - i != 3)
		die_arg("expected <target> <linkpath> <image> (use --help)");

	a->target = argv[i];
	a->linkpath = argv[i + 1];
	a->image = argv[i + 2];

	if (!a->symbolic)
		die_arg("only symbolic links are supported (use -s)");

	a->imgfd = open(a->image, O_RDWR);
	if (a->imgfd < 0)
		die_errno("open");
}

static void create_symlink(struct brkfs_ctx *ctx, uint32_t parent_ino,
			   const char *name, const char *target)
{
	size_t len = strlen(target);
	uint64_t max = max_inode_file_bytes(ctx);
	struct brkfs_inode inode = { 0 };
	uint64_t nblocks;
	size_t off = 0;

	if (len == 0)
		die_arg("symlink target must not be empty");
	if ((uint64_t)len > max || len > UINT32_MAX)
		die_prog("symlink target too long (max %" PRIu64 " bytes)",
			 max);
	if (lookup_dir_entry(ctx, parent_ino, name) != 0)
		die_prog("destination already exists: %s", name);

	alloc_inode(ctx, &inode, S_IFLNK | 0777, 0, 0);

	nblocks = div_round_up_u64(len, ctx->block_size);
	for (uint64_t i = 0; i < nblocks; i++) {
		uint8_t *blockbuf = xmalloc(ctx->block_size);
		size_t chunk = ctx->block_size;
		uint32_t bno;

		if (off + chunk > len)
			chunk = len - off;

		memset(blockbuf, 0, ctx->block_size);
		memcpy(blockbuf, target + off, chunk);

		bno = alloc_data(ctx);
		assign_inode_bno(ctx, &inode, i, bno);
		write_block(ctx, bno, blockbuf);
		free(blockbuf);
		off += chunk;
	}

	inode.i_size = (uint32_t)len;
	write_inode(ctx, &inode);
	add_dir_entry(ctx, parent_ino, name, DT_LNK, inode.i_ino);
}

int cmd_ln(int argc, char *argv[])
{
	struct ln_args args = { 0 };
	struct brkfs_ctx ctx = { 0 };
	struct brkfs_super_block sb = { 0 };
	struct brkfs_path path;
	uint32_t existing;

	parse_args(&args, argc, argv);
	open_ctx(args.imgfd, &ctx);

	if (args.have_uid)
		ctx.owner_uid = args.owner_uid;
	if (args.have_gid)
		ctx.owner_gid = args.owner_gid;

	existing = resolve_path(&ctx, args.linkpath, 0, &path);
	if (existing != 0)
		die_prog("destination already exists: %s", args.linkpath);
	if (path.basename[0] == '\0')
		die_prog("invalid link path: %s", args.linkpath);

	create_symlink(&ctx, path.parent_ino, path.basename, args.target);

	ctx_to_super(&ctx, &sb);
	write_super(&ctx, &sb);
	if (fsync(ctx.imgfd) < 0)
		die_errno("fsync");

	close(args.imgfd);
	return EXIT_SUCCESS;
}
