/* Which repository a path belongs to.
 *
 * Every repository is one SQLite file, /sd/git/NAME.db, and nothing else lists
 * them: the files are the list.  Its worktrees are CZGIT_ROOT "NAME" and
 * CZGIT_ROOT "NAME@TREE", so a path tells its repository.  "" is the local
 * store of `git init` without a name (older versions had only that one); its
 * worktrees have names of their own.  lib/czgit/repo.c is the only place that
 * knows where the files are. */
#pragma once
#include <cz/types.h>

#define CZGIT_REPO  48          /* bytes of a repository or worktree name */
#define CZGIT_REPOS 32
#define CZGIT_LOCAL "local"     /* what people call "" */

/* The path of the database file; -1 = not a valid name. */
int czgit_repo_file(const char *repo, char *path, size_t size);
bool czgit_repo_exists(const char *repo);
/* Fills names[0..max), "" first, then sorted.  The number of repositories. */
int czgit_repo_list(char (*names)[CZGIT_REPO], int max);
/* The repository of a path in a worktree, or of a worktree's name. */
void czgit_repo_of(const char *path, char repo[CZGIT_REPO]);
/* The same for a working directory.  Outside of the worktrees: the local store,
 * or the only repository.  -1 and a message when there is none or a choice. */
int czgit_repo_pick(const char *cwd, char repo[CZGIT_REPO], char error[100]);
/* The full name of a worktree called name in repo ("fix" -> "NAME@fix"); -1 = invalid. */
int czgit_repo_tree(const char *repo, const char *name, char tree[CZGIT_REPO]);
/* Files that belong to the stores and must not be committed. */
bool czgit_repo_owns(const char *path);
