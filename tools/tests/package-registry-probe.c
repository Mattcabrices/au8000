#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include "../tvui-packages.h"
int main(void) {
 const char *dir="/opt/usr/local/au8000/apps/active";
 const char *file="/opt/usr/local/au8000/apps/active/au-system.app";
 pkg_load(dir);
 printf("LOAD count=%d rejected=%d omitted=%d env=%s\n",installed_package_count,installed_package_rejected,installed_package_omitted,getenv("AU8000_APP_CATALOG")?getenv("AU8000_APP_CATALOG"):"unset");
 int input=open(file,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
 printf("OPEN fd=%d errno=%d\n",input,errno);
 if(input<0)return 1;
 struct stat st; int rc=fstat(input,&st);
 printf("FSTAT rc=%d errno=%d size=%lld mode=%o\n",rc,errno,(long long)st.st_size,st.st_mode);
 char text[4098]; ssize_t n=read(input,text,4097); close(input);
 printf("READ bytes=%zd errno=%d\n",n,errno);
 if(n>0&&n<4098) {text[n]=0; printf("DATA_START\n%sDATA_END\n",text);struct installed_package p;
 printf("PARSE rc=%d\n",pkg_parse(text,(size_t)n,&p));}
 return 0;
}
