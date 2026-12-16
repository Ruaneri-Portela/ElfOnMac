/* Pure Linux C-locale helpers. No host callbacks or opaque host objects. */
#ifndef EOM_LIBC_STUB_PURE_H
#define EOM_LIBC_STUB_PURE_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
static inline int eom_ascii_lower(int c){return c>='A'&&c<='Z'?c+32:c;}
static inline int eom_ascii_upper(int c){return c>='a'&&c<='z'?c-32:c;}
static inline int eom_ascii_alpha(int c){return (c>='A'&&c<='Z')||(c>='a'&&c<='z');}
static inline int eom_ascii_digit(int c){return c>='0'&&c<='9';}
static inline int eom_ascii_space(int c){return c==' '||(c>=9&&c<=13);}
static inline int eom_ascii_xdigit(int c){return eom_ascii_digit(c)||(eom_ascii_lower(c)>='a'&&eom_ascii_lower(c)<='f');}
static inline int eom_ascii_cmp(const char *a,const char *b,size_t n){
  while(n--){int x=eom_ascii_lower((unsigned char)*a++),y=eom_ascii_lower((unsigned char)*b++);
    if(x!=y||!x)return x-y;}
  return 0;
}
static inline size_t eom_strlcpy(char *dst,const char *src,size_t n){
  size_t len=strlen(src);
  if(n){size_t copy=len<n-1?len:n-1;memcpy(dst,src,copy);dst[copy]=0;}
  return len;
}
static inline size_t eom_strlcat(char *dst,const char *src,size_t n){
  size_t len=0;while(len<n&&dst[len])len++;
  if(len==n)return n+strlen(src);
  return len+eom_strlcpy(dst+len,src,n-len);
}
static inline void *eom_memrchr(const void *p,int c,size_t n){
  const unsigned char *s=p;
  while(n){--n;if(s[n]==(unsigned char)c)return (void *)(s+n);}
  return NULL;
}
static inline void *eom_memmem(const void *p,size_t n,const void *q,size_t m){
  const unsigned char *s=p;
  if(!m)return (void *)p;
  if(m>n)return NULL;
  /* Use memchr to skip non-candidates; bounded by supplied lengths. */
  for(size_t i=0;i<=n-m;){
    const unsigned char *at=memchr(s+i,*(const unsigned char *)q,n-m-i+1);
    if(!at)return NULL;
    if(!memcmp(at,q,m))return (void *)at;
    i=(size_t)(at-s)+1;
  }
  return NULL;
}
static inline char *eom_strchrnul(const char *s,int c){
  while(*s&&(unsigned char)*s!=(unsigned char)c)s++;
  return (char *)s;
}
static inline char *eom_strcasestr(const char *s,const char *needle){
  size_t n=strlen(needle);
  if(!n)return (char *)s;
  for(;*s;s++)if(!eom_ascii_cmp(s,needle,n))return (char *)s;
  return NULL;
}
static inline char *eom_strsep(char **p,const char *delim){
  if(!p||!*p)return NULL;
  char *start=*p,*end=start+strcspn(start,delim);
  if(*end){*end=0;*p=end+1;}else *p=NULL;
  return start;
}
static inline char *eom_strtok_r(char *s,const char *delim,char **save){
  if(!save)return NULL;
  if(!s)s=*save;
  if(!s)return NULL;
  s+=strspn(s,delim);
  if(!*s){*save=s;return NULL;}
  char *end=s+strcspn(s,delim);
  if(*end)*end++=0;
  *save=end;return s;
}
static inline char *eom_stpcpy(char *a,const char *b){
  size_t n=strlen(b);memcpy(a,b,n+1);return a+n;
}
static inline char *eom_stpncpy(char *a,const char *b,size_t n){
  size_t k=0;while(k<n&&b[k])k++;
  if(k)memcpy(a,b,k);
  if(k<n)memset(a+k,0,n-k);
  return a+k;
}
#endif
