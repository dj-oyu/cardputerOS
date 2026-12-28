#ifdef CZ_CZGIT
#include "store.h"
#include <cz/vfs.h>
#include <cz/mem.h>
#include <cz/utf8.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdarg.h>

static int fail(czgit_reply_t *out,const char *why)
{
    if (!*out->error) strlcpy(out->error,why,sizeof out->error);
    return -1;
}

static int print(czgit_reply_t *out,const char *fmt,...)
{
    size_t n=strlen(out->text),left=sizeof out->text-n;
    va_list ap;
    va_start(ap,fmt);
    int len=vsnprintf(out->text+n,left,fmt,ap);
    va_end(ap);
    return len<0 || (size_t)len>=left ? fail(out,"Output exceeds 4 KiB; narrow the query") : 0;
}

/* Read commands can span multiple port replies. Never page a mutation. */
int czgit_line(czgit_reply_t *out,const char *fmt,...)
{
    if (out->more) return 0;
    va_list ap;
    va_start(ap,fmt);
    char *line=sqlite3_vmprintf(fmt,ap);
    va_end(ap);
    if (!line) return -1;
    size_t len=strlen(line),used=strlen(out->text);
    if ((size_t)out->first>=len) out->first-=len;
    else {
        len-=out->first;
        size_t n=cz_utf8_truncate(line+out->first,len,CZGIT_PAGE-used);
        memcpy(out->text+used,line+out->first,n);
        out->first=0;
        out->more=n<len;
    }
    sqlite3_free(line);
    return 0;
}

static int run(sqlite3 *db,const char *sql)
{
    return sqlite3_exec(db,sql,NULL,NULL,NULL);
}

/* Only the final public tip is logged. A replay can move the private
 * tip dozens of times before the enclosing transaction commits. */
int czgit_snapshot(sqlite3 *db)
{
    return run(db,"CREATE TABLE IF NOT EXISTS moves(seq INTEGER PRIMARY KEY,branch TEXT,oid TEXT,op TEXT);"
                  "CREATE TEMP TABLE IF NOT EXISTS initial(name,rev);DELETE FROM initial;"
                  "INSERT INTO initial SELECT name,rev FROM tips");
}

int czgit_logged_commit(sqlite3 *db,const char *op)
{
    if (strcmp(op,"bisect") && !sqlite3_table_column_metadata(db,"main","hunt","branch",NULL,NULL,NULL,NULL,NULL)) {
        if (czgit_exec(db,"SELECT 1 FROM hunt h JOIN initial i ON i.name=h.branch LEFT JOIN tips t "
                          "ON t.name=i.name WHERE t.rev IS NOT i.rev")) return -1;
    }
    if (czgit_exec(db,"INSERT INTO moves(branch,oid,op) SELECT i.name,r.oid,? FROM initial i "
                      "JOIN revisions r ON r.id=i.rev LEFT JOIN tips t USING(name) WHERE t.rev IS NOT i.rev",op))
        return -1;
    return run(db,"COMMIT");
}

static sqlite3_stmt *query(sqlite3 *db,const char *fmt,...)
{
    va_list ap;
    va_start(ap,fmt);
    char *sql=sqlite3_vmprintf(fmt,ap);
    va_end(ap);
    sqlite3_stmt *s=NULL;
    if (sql) sqlite3_prepare_v2(db,sql,-1,&s,NULL);
    sqlite3_free(sql);
    return s;
}

static const char *col(sqlite3_stmt *s,int i)
{
    return (const char *)sqlite3_column_text(s,i);
}

static int one(sqlite3_stmt *s,char oid[65])
{
    if (!s) return -1;
    bool ok=sqlite3_step(s)==SQLITE_ROW && col(s,0) && strlcpy(oid,col(s,0),65)<65 &&
            sqlite3_step(s)==SQLITE_DONE;
    sqlite3_finalize(s);
    return ok ? 0 : -1;
}

static int number(const char *p)
{
    if (!*p) return -1;
    int n=0;
    while (*p) {
        if (*p<'0' || *p>'9' || n>9999999) return -1;
        n=n*10+*p++-'0';
    }
    return n;
}

static int ref(sqlite3 *db,const czgit_request_t *q,const char *name,char oid[65])
{
    if (!name || !strcmp(name,"HEAD") || !strcmp(name,"HEAD@{0}")) {
        strcpy(oid,q->oid);
        return *oid ? 0 : -1;
    }
    if (!strncmp(name,"HEAD@{",6) && strlen(name)<20 && name[strlen(name)-1]=='}') {
        char num[20];
        strcpy(num,name+6);
        num[strlen(num)-1]=0;
        int n=number(num);
        if (n<1) return -1;
        return one(query(db,"SELECT m.oid FROM moves m JOIN revisions USING(oid) WHERE branch=%Q "
                            "ORDER BY seq DESC LIMIT 1 OFFSET %d",q->branch,n-1),oid);
    }
    const char *tilde=strchr(name,'~');
    if (tilde) {
        char base[128],src[65];
        size_t n=tilde-name;
        int back=tilde[1] ? number(tilde+1) : 1;
        if (n>=sizeof base || back<0) return -1;
        memcpy(base,name,n); base[n]=0;
        if (ref(db,q,base,src)) return -1;
        return one(query(db,"WITH RECURSIVE chain(id,n) AS (SELECT id,0 FROM revisions WHERE oid=%Q "
                            "UNION ALL SELECT parent,n+1 FROM chain JOIN revisions USING(id) "
                            "WHERE parent>id AND n<%d) SELECT oid FROM chain JOIN revisions USING(id) WHERE n=%d",
                         src,back,back),oid);
    }
    if (!one(query(db,"SELECT oid FROM tips JOIN revisions ON id=rev WHERE name=%Q",name),oid)) return 0;
    if (!one(query(db,"SELECT oid FROM tags JOIN revisions ON id=rev WHERE name=%Q",name),oid)) return 0;
    if (!czgit_remote_ref(db,name,oid)) return 0;
    if (!*name || name[strspn(name,"0123456789abcdef")]) return -1;
    return one(query(db,"SELECT oid FROM revisions WHERE oid>=%Q AND oid<%Q||'g' LIMIT 2",name,name),oid);
}

static int refs(sqlite3 *db,const czgit_request_t *q,int n,char **a,czgit_reply_t *out)
{
    sqlite3_stmt *s=NULL;
    char oid[65];
    if (!strcmp(q->other,"reflog") && n<=1) {
        const char *branch=n ? a[0] : q->branch;
        s=query(db,"SELECT oid,'tip',title FROM tips JOIN revisions ON rev=id WHERE name=%Q UNION ALL "
                   "SELECT * FROM (SELECT oid,op,title FROM moves JOIN revisions USING(oid) "
                   "WHERE branch=%Q ORDER BY seq DESC)",branch,branch);
        int i=0,rc;
        if (!s) return -1;
        while ((rc=sqlite3_step(s))==SQLITE_ROW)
            if (czgit_line(out,"%.12s %s@{%d} %s %s\n",col(s,0),branch,i++,col(s,1),col(s,2))) break;
        sqlite3_finalize(s);
        return rc==SQLITE_DONE && i ? 0 : -1;
    }
    if (!strcmp(q->other,"tag") && n<=2) {
        if (!n) s=query(db,"SELECT name,oid FROM tags JOIN revisions ON rev=id ORDER BY name");
        else if (!strcmp(a[0],"-d") && n==2) {
            if (czgit_exec(db,"DELETE FROM tags WHERE name=?",a[1]) || !sqlite3_changes(db)) return -1;
            return print(out,"Deleted tag %s",a[1]);
        } else {
            const char *name=a[0];
            if (*name=='-' || !strcmp(name,"HEAD") || strlen(name)>63 ||
                name[strspn(name,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.")] ||
                strstr(name,"..") || *name=='.' || name[strlen(name)-1]=='.' ||
                ref(db,q,n==2?a[1]:NULL,oid) ||
                czgit_exec(db,"INSERT INTO tags SELECT ?1,id FROM revisions WHERE oid=?2 "
                              "AND NOT EXISTS(SELECT 1 FROM tips WHERE name=?1)",name,oid) ||
                sqlite3_changes(db)!=1) return fail(out,"Invalid tag, duplicate or unknown revision");
            return print(out,"tag %s %.12s",name,oid);
        }
    } else if (!strcmp(q->other,"describe")) {
        if (n && !strcmp(*a,"--tags")) { n--; a++; }
        if (n>1 || ref(db,q,n?a[0]:NULL,oid)) return -1;
        s=query(db,"WITH RECURSIVE chain(id,n) AS (SELECT id,0 FROM revisions WHERE oid=%Q UNION ALL "
                   "SELECT parent,n+1 FROM chain JOIN revisions USING(id) WHERE parent>id) "
                   "SELECT name,n FROM chain JOIN tags ON rev=id ORDER BY n,name LIMIT 1",oid);
        if (!s) return -1;
        int rc=-1;
        if (sqlite3_step(s)==SQLITE_ROW) {
            int d=sqlite3_column_int(s,1);
            rc=print(out,d?"%s-%d-g%.10s":"%s",col(s,0),d,oid);
        }
        sqlite3_finalize(s);
        return rc;
    }
    if (!s) return -1;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW)
        if (czgit_line(out,"%s %.12s\n",col(s,0),col(s,1))) break;
    sqlite3_finalize(s);
    return rc==SQLITE_DONE ? 0 : -1;
}

static int full(char *dst,const char *root,const char *path)
{
    size_t n=strlen(root);
    return !*path || *path=='/' || strpbrk(path,"\\:\r\n") || cz_path_join(dst,CZ_PATH_MAX,root,path) ||
           strncmp(dst,root,n) || dst[n]!='/' || strcmp(dst+n+1,path);
}

static int delta(sqlite3 *db,const char *root,const char *path,const char *hash,bool tracked,czgit_reply_t *out)
{
    char file[CZ_PATH_MAX],before[65];
    cz_stat_t st;
    if (full(file,root,path)) return -1;
    int rc=cz_stat(file,&st);
    if (rc && rc!=-CZ_ENOENT) return -1;
    if (!rc && !tracked) return fail(out,"Untracked file would be overwritten");
    if (!rc && (st.is_dir || czgit_save_blob(NULL,file,before,out))) return -1;
    return czgit_exec(db,"INSERT INTO delta VALUES(?,?,?)",path,rc?NULL:before,hash);
}

static int reset(sqlite3 *db,const czgit_request_t *q,const char *root,const char *oid,
                 const char *mode,czgit_reply_t *out)
{
    if (!strcmp(mode,"--soft")) {
        if (czgit_exec(db,"CREATE TEMP TABLE oldindex AS SELECT * FROM idx") ||
            czgit_exec(db,"DELETE FROM staged WHERE branch=?",q->branch) ||
            czgit_exec(db,"WITH target AS (SELECT path,hash FROM files JOIN revisions ON rev=id WHERE oid=?1),"
                          "paths AS (SELECT path FROM target UNION SELECT path FROM oldindex) "
                          "INSERT INTO staged SELECT ?2,path,oldindex.hash FROM paths LEFT JOIN target USING(path) "
                          "LEFT JOIN oldindex USING(path) WHERE target.hash IS NOT oldindex.hash",oid,q->branch)) return -1;
    } else {
        if (!strcmp(mode,"--hard")) {
            sqlite3_stmt *s=query(db,"WITH target AS (SELECT path,hash FROM files JOIN revisions ON rev=id WHERE oid=%Q),"
                "paths AS (SELECT path FROM idx UNION SELECT path FROM target UNION SELECT path FROM files "
                "JOIN tips USING(rev) WHERE name=%Q) SELECT path,target.hash,idx.hash FROM paths "
                "LEFT JOIN target USING(path) LEFT JOIN idx USING(path)",oid,q->branch);
            if (!s) return -1;
            int rc;
            while ((rc=sqlite3_step(s))==SQLITE_ROW) {
                if (!col(s,1) && !col(s,2)) continue;
                if (delta(db,root,col(s,0),col(s,1),col(s,2)!=NULL,out)) break;
            }
            sqlite3_finalize(s);
            if (rc!=SQLITE_DONE) return -1;
        } else if (strcmp(mode,"--mixed")) return -1;
        if (czgit_exec(db,"DELETE FROM staged WHERE branch=?",q->branch)) return -1;
    }
#ifdef CZ_CZGITFS
    /* Soft/mixed moves keep the visible files, including absent target paths. */
    if (strcmp(mode,"--hard") &&
        czgit_exec(db,"WITH old AS (SELECT path,hash FROM files JOIN tips USING(rev) WHERE name=?1),"
                      "new AS (SELECT path,hash FROM files JOIN revisions ON rev=id WHERE oid=?2),"
                      "paths AS (SELECT path FROM old UNION SELECT path FROM new) "
                      "INSERT OR IGNORE INTO overlay SELECT ?3,path,old.hash,0 FROM paths "
                      "LEFT JOIN old USING(path) LEFT JOIN new USING(path) WHERE old.hash IS NOT new.hash",
                      q->branch,oid,q->path)) return -1;
#endif
    if (strcmp(q->oid,oid) && czgit_retire(db,q->oid)) return -1;
    return czgit_exec(db,"UPDATE tips SET rev=(SELECT id FROM revisions WHERE oid=?),summary='',checks='' "
                         "WHERE name=?",oid,q->branch) || sqlite3_changes(db)!=1 ? -1 : 0;
}

static int move_file(sqlite3 *db,const czgit_request_t *q,const char *root,char **a,czgit_reply_t *out)
{
    char from[CZ_PATH_MAX],to[CZ_PATH_MAX],hash[65];
    char exists[65];
    if (full(from,root,a[0]) || full(to,root,a[1]) || !strcasecmp(from,to) ||
        one(query(db,"SELECT hash FROM idx WHERE path=%Q",a[0]),exists) ||
        !one(query(db,"SELECT hash FROM idx WHERE path=%Q",a[1]),exists) ||
        czgit_save_blob(db,from,hash,out) ||
        czgit_exec(db,"INSERT INTO delta VALUES(?,?,NULL)",a[0],hash) ||
        delta(db,root,a[1],hash,false,out)) return fail(out,"Check tracked source and unused destination");
    if (czgit_exec(db,"DELETE FROM staged WHERE branch=? AND path IN (?,?)",q->branch,a[0],a[1]) ||
        czgit_exec(db,"INSERT INTO staged SELECT ?1,path,NULL FROM files JOIN tips USING(rev) "
                      "WHERE name=?1 AND path=?2",q->branch,a[0]) ||
        czgit_exec(db,"INSERT INTO staged SELECT ?1,?2,?3 WHERE NOT EXISTS(SELECT 1 FROM files JOIN tips "
                      "USING(rev) WHERE name=?1 AND path=?2 AND hash=?3)",q->branch,a[1],hash)) return -1;
    return print(out,"Moved %s -> %s",a[0],a[1]);
}

static int clean(sqlite3 *db,const czgit_request_t *q,const char *root,int n,char **a,czgit_reply_t *out)
{
    bool force=false,dry=false,dirs=false;
    for (int i=0;i<n;i++) {
        if (*a[i]!='-' || !a[i][1] || a[i][1+strspn(a[i]+1,"fnd")]) return -1;
        force|=strchr(a[i],'f')!=NULL;
        dry|=strchr(a[i],'n')!=NULL;
        dirs|=strchr(a[i],'d')!=NULL;
    }
    if (!force && !dry) return fail(out,"Use clean -n to preview or -f to remove");
    char path[CZ_PATH_MAX];
    strcpy(path,root);
    if (run(db,"CREATE TEMP TABLE disk(path TEXT PRIMARY KEY)")) return -1;
    sqlite3_stmt *s=query(db,"INSERT INTO disk VALUES(?)");
    if (!s) return -1;
    int count=czgit_inventory(path,0,s,strlen(root)+1);
    sqlite3_finalize(s);
    if (count<0) return -1;
    if (czgit_exec(db,"SELECT 1 FROM disk WHERE lower('/'||path) LIKE '%/.gitignore' "
                      "OR lower('/'||path) LIKE '%/.git/%' OR lower('/'||path) LIKE '%/.git' LIMIT 1"))
        return fail(out,"Clean blocked: .gitignore or nested repository");
    s=query(db,"SELECT path FROM disk WHERE path COLLATE NOCASE NOT IN "
               "(SELECT path FROM idx UNION SELECT path FROM staged WHERE branch=%Q) ORDER BY path",q->branch);
    if (!s) return -1;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        const char *p=col(s,0);
        if ((!dirs && strchr(p,'/')) || *p=='.' || strstr(p,"/.")) continue;
        if (print(out,"%s %s\n",dry?"Would remove":"Removed",p) ||
            (!dry && delta(db,root,p,NULL,true,out))) break;
    }
    sqlite3_finalize(s);
    return rc==SQLITE_DONE ? 0 : -1;
}

static int bisect(sqlite3 *db,const czgit_request_t *q,const char *root,int n,char **a,czgit_reply_t *out)
{
    if (!n || run(db,"CREATE TABLE IF NOT EXISTS hunt(branch TEXT PRIMARY KEY,start INTEGER,good INTEGER,bad INTEGER)"))
        return -1;
    char bad[65],good[65],target[65];
    bool stop=!strcmp(*a,"reset"),log=!strcmp(*a,"log");
    if (!strcmp(*a,"start") && n==3) {
        if (ref(db,q,a[1],bad) || ref(db,q,a[2],good) ||
            czgit_exec(db,"INSERT INTO hunt SELECT ?1,rev,g.id,b.id FROM tips,revisions g,revisions b "
                          "WHERE name=?1 AND g.oid=?2 AND b.oid=?3",q->branch,good,bad)) return -1;
    } else if (n!=1) return -1;
    else if (!stop && !log) {
        if (strcmp(*a,"good") && strcmp(*a,"bad")) return -1;
        if (czgit_exec(db,!strcmp(*a,"good") ?
            "UPDATE hunt SET good=(SELECT rev FROM tips WHERE name=?1) WHERE branch=?1" :
            "UPDATE hunt SET bad=(SELECT rev FROM tips WHERE name=?1) WHERE branch=?1",q->branch)) return -1;
    }
    sqlite3_stmt *s=query(db,"WITH RECURSIVE chain(id,n) AS (SELECT bad,0 FROM hunt WHERE branch=%Q UNION ALL "
        "SELECT parent,n+1 FROM chain JOIN revisions USING(id) WHERE parent>id) "
        "SELECT a.oid,g.oid,b.oid,c.n,x.oid,x.title FROM hunt h JOIN revisions a ON a.id=start "
        "JOIN revisions g ON g.id=good JOIN revisions b ON b.id=bad JOIN chain c ON c.id=good "
        "JOIN chain mid ON mid.n=c.n/2 JOIN revisions x ON x.id=mid.id WHERE branch=%Q AND c.n>0",
        q->branch,q->branch);
    if (!s) return -1;
    if (sqlite3_step(s)!=SQLITE_ROW) {
        sqlite3_finalize(s);
        return fail(out,"Need distinct good..bad on one first-parent chain");
    }
    strcpy(target,col(s,stop?0:4));
    int span=sqlite3_column_int(s,3);
    int rc=print(out,"good %.12s bad %.12s\n",col(s,1),col(s,2));
    if (!rc && !stop) rc=print(out,"%s %.12s %s",span==1?"First bad":"Test",target,col(s,5));
    sqlite3_finalize(s);
    if (rc || log) return rc;
    if (czgit_exec(db,"SELECT 1 FROM staged WHERE branch=?",q->branch))
        return fail(out,"Commit or stash staged changes first");
    s=query(db,"SELECT path,hash FROM idx");
    if (!s) return -1;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        char file[CZ_PATH_MAX],hash[65];
        if (full(file,root,col(s,0)) || czgit_save_blob(NULL,file,hash,out) || strcmp(hash,col(s,1))) break;
    }
    sqlite3_finalize(s);
    if (rc!=SQLITE_DONE) return fail(out,"Commit or stash local changes first");
    if (stop && (czgit_exec(db,"DELETE FROM hunt WHERE branch=?",q->branch) ||
                 print(out,"Restored %.12s",target))) return -1;
    return reset(db,q,root,target,"--hard",out);
}

static int grep(sqlite3 *db,const czgit_request_t *q,const char *root,int n,char **a,czgit_reply_t *out)
{
    if (n && !strcmp(*a,"-n")) { a++; n--; }
    char oid[65];
    if (n<1 || n>2 || (n==2 && ref(db,q,a[1],oid))) return -1;
    sqlite3_stmt *s;
#ifdef CZ_CZGITFS
    bool virtual_work=n==1 && czgit_packed(db);
    if (virtual_work) {
        /* Enumerate the index, but read the working version. Respect
         * tombstones and staged deletions, and ignore untracked files. */
        s=query(db,"WITH head AS (" CZGIT_AT("(SELECT rev FROM tips WHERE name=%Q)") "),"
                "idx AS (SELECT path FROM head WHERE path NOT IN (SELECT path FROM staged WHERE branch=%Q) "
                "UNION ALL SELECT path FROM staged WHERE branch=%Q AND hash IS NOT NULL),"
                "visible AS MATERIALIZED (SELECT i.path,CASE WHEN o.path IS NULL THEN h.hash ELSE o.hash END hash "
                "FROM idx i LEFT JOIN head h ON i.path=h.path LEFT JOIN overlay o ON o.tree=%Q AND o.path=i.path "
                "ORDER BY i.path) SELECT path,(SELECT data FROM blobs WHERE hash=v.hash) "
                "FROM visible v WHERE hash<>''",q->branch,q->branch,q->branch,q->path);
    } else
#else
    bool virtual_work=false;
#endif
    s=n==2 ? query(db,CZGIT_SNAPSHOT(db,"(SELECT id FROM revisions WHERE oid=%Q)",
        "WITH sorted AS MATERIALIZED (","ORDER BY path) SELECT path,(SELECT data FROM blobs WHERE hash=s.hash) FROM sorted s"),oid) : query(db,"SELECT path FROM idx ORDER BY path");
    if (!s) return -1;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        char *data=NULL;
        int len;
        if (n==1 && !virtual_work) {
            char file[CZ_PATH_MAX];
            cz_stat_t st;
            if (full(file,root,col(s,0))) break;
            if (cz_stat(file,&st)==-CZ_ENOENT) continue;
            len=czgit_read_bytes(file,&data,out);
            if (len<0) break;
            data[len]=0;
        } else {
            data=(char *)col(s,1);
            len=sqlite3_column_bytes(s,1);
        }
        int err=0;
        if (data && !memchr(data,0,len) && cz_utf8_validate(data,len)) {
            int line=1;
            const char *p=data,*hit=strstr(data,*a);
            while (*p) {
                size_t k=strcspn(p,"\n");
                if (!hit) break;
                if (hit<p+k && czgit_line(out,"%s:%d:%.*s\n",col(s,0),line,(int)k,p)) { err=1; break; }
                line++;
                p+=k;
                if (*p) p++;
                if (hit<p) hit=strstr(p,*a);
            }
        }
        if (n==1 && !virtual_work) cz_free(data);
        if (err) break;
    }
    sqlite3_finalize(s);
    return rc==SQLITE_DONE ? 0 : -1;
}

/* Pair by ordered path and before/after blob IDs, then by subject.
 * Consume each candidate at most once, preferring exact matches. */
static int ranges(sqlite3 *db,const czgit_request_t *q,char **a,czgit_reply_t *out)
{
    if (run(db,"CREATE TEMP TABLE series(side INTEGER,pos INTEGER,oid TEXT,title TEXT,sig TEXT,partner INTEGER,"
               "PRIMARY KEY(side,pos))")) return -1;
    for (int i=0;i<2;i++) {
        char *sep=strstr(a[i],".."),lo[65],hi[65];
        if (!sep || sep[2]=='.') return -1;
        *sep=0;
        if (ref(db,q,a[i],lo) || ref(db,q,sep+2,hi)) return -1;
        if (czgit_exec(db,"WITH RECURSIVE a(id) AS (SELECT id FROM revisions WHERE oid=?1 UNION "
            "SELECT parent FROM links JOIN a USING(id)),b(id) AS (SELECT id FROM revisions WHERE oid=?2 UNION "
            "SELECT parent FROM links JOIN b USING(id)), src AS (SELECT * FROM revisions WHERE id IN b "
            "AND id NOT IN a AND id NOT IN (SELECT id FROM merges)), "
            "paths AS (SELECT id,path FROM src JOIN files ON rev=id UNION SELECT id,path FROM src JOIN files ON rev=parent),"
            "entries AS (SELECT s.id,p.path,coalesce(f.hash,'-') AS x,coalesce(g.hash,'-') AS y FROM src s "
            "JOIN paths p USING(id) LEFT JOIN files f ON f.rev=s.parent AND f.path=p.path "
            "LEFT JOIN files g ON g.rev=s.id AND g.path=p.path WHERE f.hash IS NOT g.hash ORDER BY s.id,p.path) "
            "INSERT INTO series SELECT ?3,row_number() OVER (ORDER BY id DESC),oid,title,"
            "(SELECT group_concat(hex(path)||':'||x||':'||y) FROM entries WHERE entries.id=src.id),NULL FROM src",
            lo,hi,i?"1":"0")) return -1;
    }
    for (int pass=0;pass<2;pass++) {
        const char *field=pass?"title":"sig";
        sqlite3_stmt *s=query(db,"WITH pairs AS (SELECT *,row_number() OVER (PARTITION BY side,%s ORDER BY pos) n "
            "FROM series WHERE partner IS NULL) SELECT a.pos,b.pos FROM pairs a JOIN pairs b "
            "ON a.%s=b.%s AND a.n=b.n WHERE a.side=0 AND b.side=1 ORDER BY a.pos",field,field,field);
        if (!s) return -1;
        int rc;
        while ((rc=sqlite3_step(s))==SQLITE_ROW)
            if (czgit_exec(db,"UPDATE series SET partner=CASE side WHEN 0 THEN ?2 ELSE ?1 END "
                              "WHERE (side=0 AND pos=?1) OR (side=1 AND pos=?2)",col(s,0),col(s,1))) break;
        sqlite3_finalize(s);
        if (rc!=SQLITE_DONE) return -1;
    }
    sqlite3_stmt *s=query(db,"SELECT a.pos,a.oid,CASE WHEN b.oid IS NULL THEN '<' WHEN a.sig=b.sig AND "
        "a.title=b.title THEN '=' ELSE '!' END,b.pos,b.oid,coalesce(b.title,a.title) FROM series a "
        "LEFT JOIN series b ON b.side=1 AND b.pos=a.partner WHERE a.side=0 UNION ALL "
        "SELECT NULL,NULL,'>',pos,oid,title FROM series WHERE side=1 AND partner IS NULL");
    if (!s) return -1;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW)
        if (czgit_line(out,"%s:%.10s %s %s:%.10s %s\n",col(s,0)?col(s,0):"-",col(s,1)?col(s,1):"-",
                  col(s,2),col(s,3)?col(s,3):"-",col(s,4)?col(s,4):"-",col(s,5))) break;
    sqlite3_finalize(s);
    return rc==SQLITE_DONE ? 0 : -1;
}

/* Formatted queries follow the chosen tip, not the dashboard timeline. */
static int log_query(sqlite3 *db,const czgit_request_t *q,int n,char **a,czgit_reply_t *out)
{
    const char *fmt="%h %s",*needle="",*name=NULL;
    int limit=-1;
    char oid[65];
    for (int i=0;i<n;i++) {
        if (!strncmp(a[i],"--format=",9)) fmt=a[i]+9;
        else if (!strncmp(a[i],"--grep=",7)) needle=a[i]+7;
        else if (!strcmp(a[i],"--oneline")) fmt="%h %s";
        else if (!strcmp(a[i],"-n") && i+1<n) {
            if ((limit=number(a[++i]))<0) return -1;
        } else if (a[i][0]!='-' && !name) name=a[i];
        else return -1;
    }
    for (const char *p=fmt;*p;p++)
        if (*p=='%' && (!*++p || !strchr("HhsBn%",*p))) return -1;
    if (ref(db,q,name,oid)) return fail(out,"Select a revision or run in a worktree");
    sqlite3_stmt *s=query(db,"WITH RECURSIVE live(id) AS (SELECT id FROM revisions WHERE oid=%Q "
        "UNION SELECT parent FROM live JOIN links USING(id)) SELECT oid,title,message FROM live "
        "JOIN revisions USING(id) WHERE instr(message,%Q)>0 ORDER BY id LIMIT %d",oid,needle,limit);
    if (!s) return -1;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        const char *p=fmt;
        while (*p && !out->more) {
            size_t len=strcspn(p,"%");
            if (len && czgit_line(out,"%.*s",(int)len,p)) goto error;
            p+=len;
            if (!*p) break;
            char code=p[1];
            const char *val=code=='%'?"%":code=='n'?"\n":col(s,code=='s'?1:code=='B'?2:0);
            if (!val || czgit_line(out,code=='h'?"%.10s":"%s",val)) goto error;
            p+=2;
        }
        if (czgit_line(out,"\n")) goto error;
        if (out->more) break;
    }
    sqlite3_finalize(s);
    return rc==SQLITE_DONE || out->more ? 0 : -1;
error:
    sqlite3_finalize(s);
    return -1;
}

int czgit_command(sqlite3 *db,const czgit_request_t *q,czgit_reply_t *out)
{
    char args[512],*a[6]={0},root[CZ_PATH_MAX],tree[48],oid[65];
    out->first=q->offset;
    strcpy(args,q->message);
    int n=0;
    for (char *p=args; p && *p;) {
        if (n==6) return -1;
        a[n++]=p;
        p=strchr(p,'\n');
        if (p) *p++=0;
    }
    const char *cmd=q->other;
    if (!strcmp(cmd,"log")) return log_query(db,q,n,a,out);
    bool move=!strcmp(cmd,"mv"),bis=!strcmp(cmd,"bisect"),remove=!strcmp(cmd,"clean");
    bool change=move || bis || remove || !strcmp(cmd,"reset");
    bool local=change || (!strcmp(cmd,"grep") && (n==1 || (n==2 && !strcmp(*a,"-n"))));
    if (local && (!*q->path || czgit_tree(db,q->branch,tree) || strcmp(tree,q->path)))
        return fail(out,"Run inside the worktree");
    snprintf(root,sizeof root,CZGIT_ROOT "%.47s",q->path);
    if (run(db,"PRAGMA synchronous=FULL;BEGIN IMMEDIATE;"
               "CREATE TABLE IF NOT EXISTS tags(name TEXT PRIMARY KEY,rev INTEGER NOT NULL);"
               "CREATE TABLE IF NOT EXISTS moves(seq INTEGER PRIMARY KEY,branch TEXT,oid TEXT,op TEXT)")) return -1;
    int rc=-1;
    if (*q->branch && (one(query(db,"SELECT oid FROM tips JOIN revisions ON rev=id WHERE name=%Q",q->branch),oid)
        || strcmp(q->oid,oid))) goto done;
    bool need_index=local;
#ifdef CZ_CZGITFS
    if (!change && czgit_packed(db)) need_index=false;
#endif
    if (need_index && czgit_exec(db,CZGIT_SNAPSHOT(db,"(SELECT rev FROM tips WHERE name=?1)",
        "CREATE TEMP TABLE idx AS SELECT * FROM (",
        ") WHERE path NOT IN (SELECT path FROM staged WHERE branch=?1) UNION ALL "
        "SELECT path,hash FROM staged WHERE branch=?1 AND hash IS NOT NULL"),q->branch)) goto done;
    if (change) {
        if (!sqlite3_table_column_metadata(db,"main","pending","tree",NULL,NULL,NULL,NULL,NULL) &&
            czgit_draft_active(db,q->path)) {
            fail(out,"Finish or abort the pending operation");
            goto done;
        }
        if (!bis && !sqlite3_table_column_metadata(db,"main","hunt","branch",NULL,NULL,NULL,NULL,NULL) &&
            czgit_exec(db,"SELECT 1 FROM hunt WHERE branch=?",q->branch)) {
            fail(out,"Finish bisect first");
            goto done;
        }
        if (czgit_snapshot(db) || run(db,"CREATE TEMP TABLE delta(path TEXT PRIMARY KEY,base TEXT,work TEXT)")) goto done;
        if (move && n==2) rc=move_file(db,q,root,a,out);
        else if (bis) rc=bisect(db,q,root,n,a,out);
        else if (remove) rc=clean(db,q,root,n,a,out);
        else if (!strcmp(cmd,"reset")) {
            const char *mode="--mixed";
            if (n && **a=='-') { mode=a[0]; a[0]=a[1]; n--; }
            if (n<=1 && !ref(db,q,n?a[0]:NULL,oid)) {
                rc=reset(db,q,root,oid,mode,out);
                if (!rc) print(out,"HEAD %.12s",oid);
            }
        }
        if (!rc) return czgit_publish_delta(db,root,cmd,out);
    } else if (!strcmp(cmd,"grep")) rc=grep(db,q,root,n,a,out);
    else if (!strcmp(cmd,"blame") && (n==1 || n==2) && !ref(db,q,n==2?a[0]:NULL,oid))
        rc=czgit_blame(db,oid,a[n-1],out);
    else if (!strcmp(cmd,"range-diff") && n==2) rc=ranges(db,q,a,out);
    else if (!strcmp(cmd,"archive") && n==3 && !strcmp(*a,"-o") && !ref(db,q,a[2],oid))
        rc=czgit_export(db,a[1],oid,false,out);
    else if (!strcmp(cmd,"bundle") && n==3 && !strcmp(*a,"create") &&
             (!strcmp(a[2],"--all") || !ref(db,q,a[2],oid)))
        rc=czgit_export(db,a[1],!strcmp(a[2],"--all")?NULL:oid,true,out);
    else if (!strcmp(cmd,"remote") || !strcmp(cmd,"branch")) rc=czgit_remotes(db,q,n,a,out);
    else rc=refs(db,q,n,a,out);
done:
    if (!rc && !run(db,"COMMIT")) return 0;
    run(db,"ROLLBACK");
    return fail(out,"Check arguments, revision or worktree state");
}
#endif
