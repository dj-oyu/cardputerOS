#ifdef CZ_CZGIT
#include "store.h"
#include <cz/vfs.h>
#include <cz/crypto.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

static int put(cz_file_t *f,const void *bytes,int size)
{
    return size && cz_write(f,bytes,size)!=size;
}

/* Only export normalized relative names, including when opening a DB
 * copied from a different machine. */
static bool safe(const char *path)
{
    char buf[CZ_PATH_MAX];
    if (!*path || *path=='/' || strpbrk(path,"\\:\r\n") ||
        cz_path_join(buf,sizeof buf,"/",path) || strcmp(buf+1,path)) return false;
    for (const char *p=path;p;) {
        size_t n=strcspn(p,"/");
        if (!n || (n==4 && !strncasecmp(p,".git",4))) return false;
        p=p[n] ? p+n+1 : NULL;
    }
    return true;
}

static int archive(sqlite3 *db,cz_file_t *f,const char *oid)
{
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,CZGIT_SNAPSHOT(db,"(SELECT id FROM revisions WHERE oid=?)",
        "WITH sorted AS MATERIALIZED (","ORDER BY path) SELECT path,(SELECT data FROM blobs WHERE hash=s.hash) FROM sorted s"),
        -1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,oid,-1,SQLITE_STATIC);
    static const u8 zeros[1024]={0};
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        const char *path=(const char *)sqlite3_column_text(s,0);
        const void *data=sqlite3_column_blob(s,1);
        int len=sqlite3_column_bytes(s,1);
        if (!path || !safe(path) || sqlite3_column_type(s,1)!=SQLITE_BLOB || (len && !data)) break;
        char h[512]={0};
        size_t n=strlen(path);
        if (n>100) {
            const char *sep=strchr(path+n-101,'/');
            if (!sep || sep-path>155) break;
            memcpy(h+345,path,sep-path);
            path=sep+1;
        }
        memcpy(h,path,strlen(path));
        memcpy(h+100,"0000644\0" "0000000\0" "0000000",24);
        sqlite3_snprintf(12,h+124,"%011o",len);
        memcpy(h+136,"00000000000",11);
        memset(h+148,' ',8);
        h[156]='0';
        memcpy(h+257,"ustar\0" "00",8);
        unsigned sum=0;
        for (int i=0;i<512;i++) sum+=(u8)h[i];
        sqlite3_snprintf(7,h+148,"%06o",sum);
        if (put(f,h,512) || put(f,data,len) || put(f,zeros,(-len)&511)) break;
    }
    sqlite3_finalize(s);
    return rc!=SQLITE_DONE || put(f,zeros,sizeof zeros);
}

/* Git bundle v3, SHA-256 object format. Keep one copy of each tree
 * and commit in the export plan. File payloads stay in the blob store. */
static void hex(const u8 digest[32],char text[65])
{
    const char *d="0123456789abcdef";
    for (int i=0;i<32;i++) {
        text[2*i]=d[digest[i]>>4];
        text[2*i+1]=d[digest[i]&15];
    }
    text[64]=0;
}

static int object(sqlite3 *db,int type,const void *data,int n,const char *hash,u8 id[32])
{
    const char *kind=type==1?"commit":type==2?"tree":"blob";
    char header[32],oid[65];
    int len=snprintf(header,sizeof header,"%s %d",kind,n);
    cz_sha256_ctx ctx;
    cz_sha256_init(&ctx);
    cz_sha256_update(&ctx,header,len+1);
    if (n) cz_sha256_update(&ctx,data,n);
    cz_sha256_final(&ctx,id);
    hex(id,oid);
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,"INSERT OR IGNORE INTO objects VALUES(?,?,?,?)",-1,&s,NULL)) return -1;
    int rc=sqlite3_bind_text(s,1,oid,-1,SQLITE_STATIC) || sqlite3_bind_int(s,2,type) ||
        (hash ? sqlite3_bind_text(s,3,hash,-1,SQLITE_STATIC) :
         sqlite3_bind_blob(s,4,n?data:"",n,SQLITE_STATIC)) || sqlite3_step(s)!=SQLITE_DONE;
    sqlite3_finalize(s);
    return rc;
}

/* An immutable directory or payload has exactly one Git object ID during
 * this export. Empty directories have a zero-length mapping and are omitted. */
enum { EMPTY_DIR=2 };

static int remember(sqlite3 *db,sqlite3_int64 key,const u8 *id)
{
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,"INSERT OR IGNORE INTO translated VALUES(?,?)",-1,&s,NULL)) return -1;
    int rc=sqlite3_bind_int64(s,1,key) ||
           sqlite3_bind_blob(s,2,id ? (const void *)id : (const void *)"",id?32:0,SQLITE_STATIC) ||
           sqlite3_step(s)!=SQLITE_DONE;
    sqlite3_finalize(s);
    return rc ? -1 : 0;
}

static int tree(sqlite3 *db,int rev,const char *prefix,int depth,sqlite3_int64 dir,u8 id[32])
{
    sqlite3_stmt *s;
    if (depth>16) return -1;
    const char *sql=dir ?
        "WITH entries AS MATERIALIZED (SELECT CASE WHEN child IS NULL THEN name ELSE name||'/' END label,"
        "p.hash,child,obj FROM edges e LEFT JOIN payload p ON p.id=e.obj WHERE e.dir=?1 ORDER BY label) "
        "SELECT label,hash,CASE WHEN t.key IS NULL AND obj IS NOT NULL THEN "
        "(SELECT data FROM blobs WHERE hash=e.hash) END,child,obj,t.git FROM entries e "
        "LEFT JOIN translated t ON t.key=coalesce(child,-obj)" :
        "WITH paths AS (SELECT substr(path,length(?1)+1) p,hash FROM files "
        "WHERE rev=?2 AND substr(path,1,length(?1))=?1), entries AS ("
        "SELECT DISTINCT CASE WHEN instr(p,'/') THEN substr(p,1,instr(p,'/')) ELSE p END name,"
        "CASE WHEN NOT instr(p,'/') THEN hash END hash FROM paths) "
        "SELECT name,hash,data FROM entries LEFT JOIN blobs USING(hash) ORDER BY name";
    if (sqlite3_prepare_v2(db,sql,-1,&s,NULL)) return -1;
    if (dir) sqlite3_bind_int64(s,1,dir);
    else {
        sqlite3_bind_text(s,1,prefix,-1,SQLITE_STATIC);
        sqlite3_bind_int(s,2,rev);
    }
    sqlite3_str *buf=sqlite3_str_new(db);
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        const char *name=(const char *)sqlite3_column_text(s,0);
        const char *hash=(const char *)sqlite3_column_text(s,1);
        if (!name || !*name || !strcasecmp(name,".git/")) break;
        u8 child[32];
        bool known=dir && sqlite3_column_type(s,5)!=SQLITE_NULL;
        if (known) {
            int n=sqlite3_column_bytes(s,5);
            if (!n && !hash) continue;
            const void *p=sqlite3_column_blob(s,5);
            if (!p || n!=32) break;
            memcpy(child,p,32);
        }
        if (hash) {
            if (!safe(name)) break;
            if (!known) {
                const void *data=sqlite3_column_blob(s,2);
                int n=sqlite3_column_bytes(s,2);
                if (sqlite3_column_type(s,2)!=SQLITE_BLOB || (n && !data) ||
                    object(db,3,data,n,hash,child) ||
                    (dir && remember(db,-sqlite3_column_int64(s,4),child))) break;
            }
            sqlite3_str_appendf(buf,"100644 %s",name);
        } else {
            char sub[CZ_PATH_MAX];
            sqlite3_int64 next=dir ? sqlite3_column_int64(s,3) : 0;
            if ((dir && next<=0) || snprintf(sub,sizeof sub,"%s%s",prefix,name)>=(int)sizeof sub) break;
            if (!known) {
                int status=tree(db,rev,sub,depth+1,next,child);
                if (status==EMPTY_DIR) continue;
                if (status) break;
            }
            sqlite3_str_appendf(buf,"40000 %.*s",(int)strlen(name)-1,name);
        }
        sqlite3_str_appendchar(buf,1,0);
        sqlite3_str_append(buf,(const char *)child,32);
    }
    sqlite3_finalize(s);
    int n=sqlite3_str_length(buf),err=sqlite3_str_errcode(buf);
    char *data=sqlite3_str_finish(buf);
    bool empty=dir && depth && !n;
    int result=rc!=SQLITE_DONE || err || (n && !data) || (!empty && object(db,2,data,n,NULL,id));
    if (!result && dir && depth) {
        if (remember(db,dir,empty ? NULL : id)) result=-1;
        else if (empty) result=EMPTY_DIR;
    }
    sqlite3_free(data);
    return result;
}

static int commits(sqlite3 *db,const char *oid)
{
    if (sqlite3_exec(db,"CREATE TEMP TABLE objects(oid TEXT PRIMARY KEY,type INTEGER,hash TEXT,data BLOB);"
                        "CREATE TEMP TABLE mapped(rev INTEGER PRIMARY KEY,git TEXT);"
                        "CREATE TEMP TABLE refs(name TEXT PRIMARY KEY,rev INTEGER)",NULL,NULL,NULL)) return -1;
    const char *root="0";
#ifdef CZ_CZGITFS
    if (czgit_packed(db)) {
        if (sqlite3_exec(db,"CREATE TEMP TABLE translated(key INTEGER PRIMARY KEY,git BLOB)",NULL,NULL,NULL))
            return -1;
        root="(SELECT dir FROM snapshots WHERE rev=r.id)";
    }
#endif
    if (oid ? czgit_exec(db,"INSERT INTO refs SELECT 'refs/heads/main',id FROM revisions WHERE oid=?",oid) :
        czgit_exec(db,"INSERT INTO refs SELECT 'refs/heads/'||name,rev FROM tips UNION ALL "
                      "SELECT 'refs/tags/'||name,rev FROM tags")) return -1;
    sqlite3_stmt *s;
    char query[512];
    snprintf(query,sizeof query,"WITH RECURSIVE live(id) AS (SELECT rev FROM refs UNION SELECT parent "
        "FROM live JOIN links USING(id)) SELECT r.id,r.parent,m.parent,r.message,coalesce(strftime('%%s',stamp),0),%s "
        "FROM live JOIN revisions r USING(id) LEFT JOIN merges m USING(id) ORDER BY r.id DESC",root);
    if (sqlite3_prepare_v2(db,query,-1,&s,NULL)) return -1;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        int rev=sqlite3_column_int(s,0);
        u8 id[32];
        if (sqlite3_column_type(s,5)==SQLITE_NULL ||
            tree(db,rev,"",0,sqlite3_column_int64(s,5),id)) break;
        char obj[65],num[16],parent[2][80]={{0}};
        hex(id,obj);
        bool valid=true;
        for (int i=0;i<2 && sqlite3_column_type(s,i+1)!=SQLITE_NULL;i++) {
            sqlite3_stmt *p;
            if (sqlite3_prepare_v2(db,"SELECT git FROM mapped WHERE rev=?",-1,&p,NULL)) { valid=false; break; }
            sqlite3_bind_int(p,1,sqlite3_column_int(s,i+1));
            if (sqlite3_step(p)!=SQLITE_ROW) valid=false;
            else snprintf(parent[i],80,"parent %s\n",sqlite3_column_text(p,0));
            sqlite3_finalize(p);
        }
        if (!valid) break;
        const char *stamp=(const char *)sqlite3_column_text(s,4);
        char *body=sqlite3_mprintf("tree %s\n%s%sauthor czgit <czgit@localhost> %s +0000\n"
            "committer czgit <czgit@localhost> %s +0000\n\n%s\n",obj,parent[0],parent[1],stamp,stamp,
            sqlite3_column_text(s,3));
        int err=!body || object(db,1,body,strlen(body),NULL,id);
        sqlite3_free(body);
        if (err) break;
        hex(id,obj);
        snprintf(num,sizeof num,"%d",rev);
        if (czgit_exec(db,"INSERT INTO mapped VALUES(?,?)",num,obj)) break;
    }
    sqlite3_finalize(s);
    return rc==SQLITE_DONE ? 0 : -1;
}

static void be32(u8 *p,unsigned v)
{
    for (int i=3;i>=0;i--) { p[i]=v&255; v>>=8; }
}

static int pack_write(cz_file_t *f,cz_sha256_ctx *ctx,const void *p,int n)
{
    if (!n) return 0;
    cz_sha256_update(ctx,p,n);
    return put(f,p,n);
}

/* Stored DEFLATE blocks avoid depending on a compressor in the app ABI. */
static int pack_object(cz_file_t *f,cz_sha256_ctx *ctx,int type,const u8 *p,int len)
{
    u8 h[16];
    int k=0,n=len;
    h[k++]=(type<<4)|(n&15);
    for (n>>=4;n;n>>=7) { h[k-1]|=128; h[k++]=n&127; }
    h[k++]=0x78; h[k++]=1;
    if (pack_write(f,ctx,h,k)) return -1;
    unsigned a=1,b=0;
    do {
        int size=len>65535 ? 65535 : len;
        h[0]=size==len;
        h[1]=size; h[2]=size>>8; h[3]=~h[1]; h[4]=~h[2];
        if (pack_write(f,ctx,h,5) || pack_write(f,ctx,p,size)) return -1;
        for (int i=0;i<size;i++) {
            a=(a+p[i])%65521;
            b=(b+a)%65521;
        }
        if (size) p+=size;
        len-=size;
    } while (len);
    be32(h,(b<<16)|a);
    return pack_write(f,ctx,h,4);
}

static int bundle(sqlite3 *db,cz_file_t *f,const char *oid)
{
    const char header[]="# v3 git bundle\n@object-format=sha256\n";
    sqlite3_stmt *s;
    if (commits(db,oid) || put(f,header,sizeof header-1) ||
        sqlite3_prepare_v2(db,"SELECT git,name FROM refs LEFT JOIN mapped USING(rev)",-1,&s,NULL)) return -1;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        const char *name=(const char *)sqlite3_column_text(s,1);
        char line[256];
        if (!sqlite3_column_text(s,0) || !safe(name) || strstr(name,"..") || strstr(name,"@{") ||
            strpbrk(name," ~^?*[") || name[strlen(name)-1]=='.') break;
        int n=snprintf(line,sizeof line,"%s %s\n",sqlite3_column_text(s,0),name);
        if (n<0 || n>=(int)sizeof line || put(f,line,n)) break;
    }
    sqlite3_finalize(s);
    if (rc!=SQLITE_DONE || put(f,"\n",1) ||
        sqlite3_prepare_v2(db,"SELECT count(*) FROM objects",-1,&s,NULL)) return -1;
    int count=sqlite3_step(s)==SQLITE_ROW ? sqlite3_column_int(s,0) : 0;
    sqlite3_finalize(s);
    cz_sha256_ctx ctx;
    cz_sha256_init(&ctx);
    u8 head[12]={'P','A','C','K',0,0,0,2};
    be32(head+8,count);
    if (!count || pack_write(f,&ctx,head,12) ||
        sqlite3_prepare_v2(db,"SELECT type,coalesce(o.data,b.data) FROM objects o LEFT JOIN blobs b USING(hash)",
                           -1,&s,NULL)) return -1;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        const u8 *p=sqlite3_column_blob(s,1);
        int n=sqlite3_column_bytes(s,1);
        if (sqlite3_column_type(s,1)!=SQLITE_BLOB || (n && !p) ||
            pack_object(f,&ctx,sqlite3_column_int(s,0),p,n)) break;
        count--;
    }
    sqlite3_finalize(s);
    u8 digest[32];
    cz_sha256_final(&ctx,digest);
    return rc!=SQLITE_DONE || count || put(f,digest,32);
}

int czgit_export(sqlite3 *db,const char *path,const char *oid,bool pack,czgit_reply_t *out)
{
    cz_file_t *f;
    if (strncmp(path,"/sd/",4) || !safe(path+4) || strchr(path+4,'/') ||
        cz_open(path,CZ_O_WRONLY|CZ_O_CREAT|CZ_O_EXCL,&f)) {
        strcpy(out->error,"Use a new file in /sd/");
        return -1;
    }
    bool failed=pack ? bundle(db,f,oid) : archive(db,f,oid);
    if (!failed && cz_fsync(f)) failed=true;
    if (cz_close(f)) failed=true;
    if (failed) {
        cz_unlink(path);
        strcpy(out->error,"Export failed; check names and space");
        return -1;
    }
    snprintf(out->text,sizeof out->text,"Created %s",path);
    return 0;
}
#endif
