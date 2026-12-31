#include "files/split_image.h"
#include <stdio.h>
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    romfs_img *m = split_image_open(argv[1],argv[2]);
    if (!m) return 1;
    for (size_t i=0;i<m->n;i++) {
        img_ent e=m->e[i];
        if(!e.type) continue;
        printf("%.*s\n",e.nlen,m->names+e.name);
        for (size_t pos=0;pos<e.b;) {
            char buf[8192];
            ssize_t n=m->reader(m->aux,e.a,pos,buf,e.b-pos<sizeof buf?e.b-pos:sizeof buf);
            if(n<=0) return 3;
            fwrite(buf,1,n,stdout);
            pos+=n;
        }
    }
    romfs_image_close(m);
    return 0;
}
