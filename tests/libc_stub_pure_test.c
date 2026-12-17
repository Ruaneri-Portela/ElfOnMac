#include "src/lib/bind/libc/libc_stub_pure.h"
#include <assert.h>
#include <stdio.h>
int main(void){
  char b[16],tiny[4];
  assert(eom_strlcpy(tiny,"abcdef",sizeof(tiny))==6&&!strcmp(tiny,"abc"));
  assert(eom_strlcat(tiny,"xyz",sizeof(tiny))==6&&!strcmp(tiny,"abc"));
  assert(eom_strlcpy(NULL,"abc",0)==3);
  assert(eom_memmem("abcabc",6,"cab",3)==(void *)("abcabc"+2)||!memcmp(eom_memmem("abcabc",6,"cab",3),"cab",3));
  assert(!eom_memmem("abc",3,"abcd",4));
  assert(eom_memrchr("abcabc",'a',6)&&!memcmp(eom_memrchr("abcabc",'a',6),"abc",3));
  assert(eom_ascii_cmp("AbC","aBc",3)==0&&eom_ascii_cmp("a","ab",5)<0);
  assert(!strcmp(eom_strcasestr("AbCd","BC"),"bCd"));
  assert(eom_strcasestr("a","ab")==NULL);
  assert(eom_ascii_alpha('Z')&&!eom_ascii_alpha(0xff)&&eom_ascii_xdigit('f')&&!eom_ascii_xdigit('g'));
  assert(eom_stpcpy(b,"abc")==b+3&&!strcmp(b,"abc"));
  assert(eom_stpncpy(b,"x",4)==b+1&&b[3]==0);
  char tokens[]=",a,,b",*p=tokens;
  assert(!strcmp(eom_strsep(&p,","),"")&&!strcmp(eom_strsep(&p,","),"a"));
  assert(!strcmp(eom_strsep(&p,","),"")&&!strcmp(eom_strsep(&p,","),"b")&&!p);
  char list[]=":a::b",*save=NULL;
  assert(!strcmp(eom_strtok_r(list,":",&save),"a"));
  assert(!strcmp(eom_strtok_r(NULL,":",&save),"b"));
  assert(!eom_strtok_r(NULL,":",&save));
  puts("libc pure string and C-locale helpers passed");
}
