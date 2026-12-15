#pragma once
#ifdef _WIN32
#include <windows.h>
#include <stdio.h>
#include <string.h>

// SLUS-20669 stores all seven saves in one file. Keep the copies outside
// the guest directory so they never appear in memory card enumeration.
static int mc_backup_before_change(const char* root,const char* norm,const char* source)
{
    if (_stricmp(norm,"/BASLUS-20669/BASLUS-20669")) return 1;
    WIN32_FILE_ATTRIBUTE_DATA info;
    if(!GetFileAttributesExA(source,GetFileExInfoStandard,&info))return 0;
    if(info.nFileSizeHigh || info.nFileSizeLow!=71940)return 1;
    char dir[640],paths[4][720],temp[740];
    if(snprintf(dir,sizeof dir,"%s/../backups",root)>=(int)sizeof dir)return 0;
    if(!CreateDirectoryA(dir,NULL) && GetLastError()!=ERROR_ALREADY_EXISTS)return 0;
    for(int i=0;i<4;i++)snprintf(paths[i],sizeof paths[i],"%s/BASLUS-20669.%d.bak",dir,i+1);
    snprintf(temp,sizeof temp,"%s.%lu.tmp",paths[0],GetCurrentProcessId());
    // Do not rotate identical snapshots when a writable handle was only read.
    FILE* a=fopen(source,"rb"),*b=fopen(paths[0],"rb");
    int same=a && b;
    if(same){
        unsigned char x[4096],y[4096];
        for(;;){
            size_t n=fread(x,1,sizeof x,a),m=fread(y,1,sizeof y,b);
            if(n!=m || memcmp(x,y,n) || ferror(a) || ferror(b)){same=0;break;}
            if(!n)break;
        }
    }
    if(a)fclose(a);
    if(b)fclose(b);
    if(same)return 1;
    if(!CopyFileA(source,temp,FALSE))return 0;
    // Each rename replaces a single generation. Keep the most recent
    // snapshot in place until the new copy is ready to publish.
    int ok=1;
    for(int i=3;i>=2;i--){
        if(!MoveFileExA(paths[i-1],paths[i],MOVEFILE_REPLACE_EXISTING) && GetLastError()!=ERROR_FILE_NOT_FOUND){ok=0;break;}
    }
    if(ok && !CopyFileA(paths[0],paths[1],FALSE) && GetLastError()!=ERROR_FILE_NOT_FOUND)ok=0;
    if(ok && MoveFileExA(temp,paths[0],MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))return 1;
    DeleteFileA(temp);
    return 0;
}
#endif
