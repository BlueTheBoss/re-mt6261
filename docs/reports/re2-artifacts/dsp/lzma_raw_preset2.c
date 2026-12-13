#include <lzma.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned char *readall(const char *path, size_t *len_out){
 FILE *f=fopen(path,"rb"); if(!f){perror(path);exit(1);}
 fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
 unsigned char *b=malloc(n?n:1); if(fread(b,1,n,f)!=(size_t)n){perror("fread");exit(1);} fclose(f); *len_out=n; return b;
}
int main(int argc,char**argv){
 if(argc!=9){fprintf(stderr,"usage: %s dict in out dict_size lc lp pb [dict_offset_from_end? unused]\n",argv[0]);return 2;}
 size_t dict_len, in_len;
 unsigned char *dict=readall(argv[1],&dict_len);
 unsigned char *in=readall(argv[2],&in_len);
 FILE *out=fopen(argv[3],"wb"); if(!out){perror(argv[3]);return 1;}
 unsigned long dict_size=strtoul(argv[4],NULL,0);
 int lc=atoi(argv[5]), lp=atoi(argv[6]), pb=atoi(argv[7]);
 size_t dict_use=dict_len;
 if(argc>8) dict_use=strtoul(argv[8],NULL,0); /* if >0 and <dict_len, use last dict_use bytes */
 const unsigned char *dict_ptr=dict;
 if(dict_use==0) dict_use=dict_len;
 if(dict_use<dict_len){ dict_ptr=dict+(dict_len-dict_use); }
 lzma_options_lzma opt; memset(&opt,0,sizeof(opt));
 opt.dict_size=(uint32_t)dict_size;
 opt.preset_dict=dict_ptr;
 opt.preset_dict_size=(uint32_t)dict_use;
 opt.lc=lc; opt.lp=lp; opt.pb=pb;
 lzma_filter filters[2]; filters[0].id=LZMA_FILTER_LZMA1; filters[0].options=&opt;
 filters[1].id=LZMA_VLI_UNKNOWN; filters[1].options=NULL;
 lzma_stream strm=LZMA_STREAM_INIT;
 lzma_ret r=lzma_raw_decoder(&strm,filters);
 if(r!=LZMA_OK){fprintf(stderr,"raw_decoder init ret=%d\n",r);return 1;}
 strm.next_in=in; strm.avail_in=in_len;
 unsigned char obuf[65536]; size_t total_out=0;
 for(;;){
   strm.next_out=obuf; strm.avail_out=sizeof(obuf);
   r=lzma_code(&strm,LZMA_FINISH);
   size_t have=sizeof(obuf)-strm.avail_out;
   if(have) fwrite(obuf,1,have,out);
   total_out+=have;
   if(r==LZMA_STREAM_END) break;
   if(r!=LZMA_OK){fprintf(stderr,"lzma_code ret=%d total_out=%zu avail_in=%zu consumed=%zu\n",r,total_out,strm.avail_in,in_len-strm.avail_in); fclose(out); return 1;}
   if(strm.avail_in==0 && have==0){fprintf(stderr,"stalled total_out=%zu\n",total_out); return 1;}
 }
 fprintf(stderr,"OK total_out=%zu consumed_in=%zu leftover_in=%zu\n",total_out,in_len-strm.avail_in,strm.avail_in);
 fclose(out);
 lzma_end(&strm);
 return 0;
}
