/* Git remotes, the part that works on the database.  services/czgit/remote.c
 * does the network part in the caller's thread and hands one job at a time to
 * the czgit service (CZGIT_REMOTE), so no lock is held while it waits for a
 * server.  Tables: git_remotes, git_refs, git_upstream (what `git remote`
 * shows), git_commits, git_trees, git_blobs (Git's names for what is here). */
#pragma once
#include <cz/czgit.h>

typedef struct { char name[200], oid[41], peeled[41]; } czgit_ref_t;

enum czgit_job_kind { CZGIT_JOB_STATE, CZGIT_JOB_IMPORT, CZGIT_JOB_PACK, CZGIT_JOB_PUSHED };

typedef struct {
    enum czgit_job_kind kind;
    char repo[CZGIT_REPO];
    char remote[48];            /* "" = the branch's, or the only one */
    char url[256];
    char branch[128];           /* local branch or tag; clone: out, the new branch */
    char ref[200];              /* push: refs/heads/... on the server; state: the upstream, "" if none */
    /* the refs of the server (import: the ones to record; push: all of them) */
    const czgit_ref_t *refs;
    int nrefs;
    /* STATE */
    char *have, *shallow;       /* malloc'd lines of 40 digits and '\n' */
    char *tracked;              /* malloc'd lines: branch names already fetched */
    /* IMPORT */
    const u8 *pack;             /* NULL: nothing new to store */
    size_t pack_len;
    bool clone;                 /* add the remote and a branch for refs[0] */
    int commits, hidden;        /* out */
    char upstream[48];          /* out of STATE: the remote that branch follows */
    /* PACK, PUSHED */
    bool force, accepted, delete, track;    /* track: push -u */
    char ident[200];            /* "Name <mail>" */
    char old[41], new[41];
    u8 *out;                    /* malloc'd pack */
    size_t out_len;
    int objects, *fresh, nfresh;
    char *note;                 /* malloc'd text for the user, or NULL */
} czgit_job_t;

int  czgit_job(czgit_job_t *job, czgit_reply_t *out);           /* services/czgit: runs it in the service */
void czgit_job_free(czgit_job_t *job);
#define CZGIT_URL_HELP "Use OWNER/REPO, https://HOST/PATH (without a password) or git@HOST:PATH"
/* "owner/repo" becomes GitHub's https URL.  https URLs, "ssh://[user@]host[:port]/path" and
 * "user@host:path" stay as they are; anything else is an error. */
int  czgit_remote_url(const char *in, char *url, size_t size);
typedef struct {
    char user[64], host[128], path[256];
    u16 port;
} czgit_ssh_t;
int  czgit_ssh_parts(const char *url, czgit_ssh_t *out);    /* -1: not an SSH address */
