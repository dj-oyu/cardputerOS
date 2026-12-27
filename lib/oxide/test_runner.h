/* Build a virtual entry beside the tests. No temporary files or .oxc in Git. */
static int execute_tests(launch_t *r)
{
    enum { MAX_FILES=64, NAME_SIZE=96 };
    char (*names)[NAME_SIZE]=cz_malloc(MAX_FILES*NAME_SIZE);
    if (!names) return 1;
    cz_dir_t *dir=NULL;
    char *src=NULL,*bundle=NULL;
    int count=0,rc=1;
    char path[CZ_PATH_MAX],error[256]={0};
    if ((strncmp(r->input,"/sd/",4) && strncmp(r->input,"/wt/",4) && strcmp(r->input,"/sd")) ||
        snprintf(path,sizeof path,"%s/__cz_test_entry.mjs",r->input)>=(int)sizeof path ||
        cz_opendir(r->input,&dir)<0) {
        cz_tty_puts(r->tty,"node --test: expected an SD or worktree directory\n");
        goto done;
    }
    cz_dirent_t de;
    int next;
    while ((next=cz_readdir(dir,&de))>0) {
        const char *name=de.name,*dot=strrchr(name,'.');
        if (de.is_dir || !dot || (strcmp(dot,".js") && strcmp(dot,".ts") &&
            strcmp(dot,".jsx") && strcmp(dot,".tsx") && strcmp(dot,".mjs"))) continue;
        if (!(dot-name==4 && !strncmp(name,"test",4)) &&
            !(dot-name>=5 && !memcmp(dot-5,".test",5))) continue;
        if (count==MAX_FILES || strlen(name)>=NAME_SIZE ||
            strspn(name,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")!=strlen(name)) {
            cz_tty_puts(r->tty,"node --test: unsupported test name or more than 64 files\n");
            goto done;
        }
        int i=count++;
        while (i && strcmp(names[i-1],name)>0) {
            strcpy(names[i],names[i-1]);
            --i;
        }
        strcpy(names[i],name);
    }
    if (next<0) goto done;
    cz_closedir(dir);
    dir=NULL;
    if (!count) {
        cz_tty_puts(r->tty,"# tests 0 pass 0 fail 0\n");
        rc=0;
        goto done;
    }
    size_t capacity=128+count*(NAME_SIZE+16);
    src=cz_malloc(capacity);
    if (!src) goto done;
    strcpy(src,"import {run} from 'node:test';\n");
    for (int i=0;i<count;i++) {
        size_t n=strlen(src);
        snprintf(src+n,capacity-n,"import './%s';\n",names[i]);
    }
    strcat(src,"await run();\n");
    rc=cz_esbuild_preview(r->tty,path,src,strlen(src),error,sizeof error,&bundle);
    if (rc) cz_tty_printf(r->tty,"node --test: %s\n",error);
    else rc=execute_js(r,(const u8 *)bundle,strlen(bundle),false);
done:
    if (dir) cz_closedir(dir);
    cz_free(src);
    cz_free(names);
    cz_free(bundle);
    return rc;
}
