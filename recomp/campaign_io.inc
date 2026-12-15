#include "campaign.h"
#include <stddef.h>
// One 0x100-byte header, seven 0x2800-byte play records, trailing checksum.
// Never open the game's file for writing. A stale sidecar fails closed.
typedef struct {
    uint64_t fingerprint;
    uint32_t version,slot;
    CampaignRun run;
    uint32_t checksum;
} CampaignDisk;
static uint64_t campaign_hash(const void *data,size_t size){
    const unsigned char *p=(const unsigned char*)data;
    uint64_t hash=14695981039346656037ULL;
    while(size--)hash=(hash^*p++)*1099511628211ULL;
    return hash;
}
static int campaign_key(const char *root,unsigned slot,CampaignDisk *disk,char *path){
    if(slot>=7 || !root || !root[0] || strlen(root)>510)return 0;
    char card[640];
    snprintf(card,sizeof card,"%s/BASLUS-20669/BASLUS-20669",root);
    FILE *file=fopen(card,"rb");
    if(!file)return 0;
    unsigned char record[0x2800];
    int valid=!fseek(file,0,SEEK_END) && ftell(file)==71940 &&
        !fseek(file,256+slot*sizeof record,SEEK_SET) &&
        fread(record,1,sizeof record,file)==sizeof record;
    fclose(file);
    if(!valid || record[0]==255 && record[1]==255 && record[2]==255 && record[3]==255)return 0;
    disk->version=1;
    disk->slot=slot;
    disk->fingerprint=campaign_hash(record,sizeof record);
    snprintf(path,640,"%s/../campaign-%u.dat",root,slot+1);
    return 1;
}
int campaign_store(const char *root,unsigned slot,const CampaignRun *run){
    CampaignDisk disk={0};
    char path[640],tmp[700];
    if(!campaign_key(root,slot,&disk,path))return 0;
    disk.run=*run;
    disk.checksum=(uint32_t)campaign_hash(&disk,offsetof(CampaignDisk,checksum));
    snprintf(tmp,sizeof tmp,"%s.%lu.tmp",path,GetCurrentProcessId());
    HANDLE out=CreateFileA(tmp,GENERIC_WRITE,0,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    if(out==INVALID_HANDLE_VALUE)return 0;
    DWORD n=0;
    int ok=WriteFile(out,&disk,sizeof disk,&n,NULL)&&n==sizeof disk&&FlushFileBuffers(out);
    CloseHandle(out);
    if(ok && MoveFileExA(tmp,path,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))return 1;
    DeleteFileA(tmp);
    return 0;
}
int campaign_restore(const char *root,unsigned slot,CampaignRun *run){
    CampaignDisk disk={0},saved;
    memset(run,0,sizeof *run);
    char path[640];
    if(!campaign_key(root,slot,&disk,path))return 0;
    FILE *in=fopen(path,"rb");
    if(!in)return 0;
    int ok=fread(&saved,1,sizeof saved,in)==sizeof saved && fgetc(in)==EOF;
    fclose(in);
    if(!ok || saved.version!=disk.version || saved.slot!=slot ||
       disk.fingerprint!=saved.fingerprint ||
       saved.checksum!=(uint32_t)campaign_hash(&saved,offsetof(CampaignDisk,checksum)))return 0;
    *run=saved.run;
    return 1;
}
