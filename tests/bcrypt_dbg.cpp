#include <windows.h>
#include <bcrypt.h>
#include <cstdio>
int main(){
    BCRYPT_ALG_HANDLE alg=nullptr;
    NTSTATUS st=BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    printf("open sha hmac: %08lx alg=%p\n",(unsigned long)st,(void*)alg);
    BCRYPT_HASH_HANDLE hh=nullptr;
    unsigned char key[4]={'k','e','y',0};
    st=BCryptCreateHash(alg,&hh,key,16,nullptr,0,0); // key is const in real code; testing with key buffer
    printf("createhash flags0: %08lx\n",(unsigned long)st);
    if(st>=0){ unsigned char out[32]; st=BCryptHashData(hh,(PUCHAR)"abc",3,0); printf("hashdata %08lx\n",(unsigned long)st); st=BCryptFinishHash(hh,out,32,0); printf("finish %08lx out0=%02x\n",(unsigned long)st,out[0]); BCryptDestroyHash(hh);}
    st=BCryptCreateHash(alg,&hh,key,16,nullptr,0,BCRYPT_HASH_REUSABLE_FLAG);
    printf("createhash reusable: %08lx\n",(unsigned long)st);
    if(st>=0) BCryptDestroyHash(hh);

    BCRYPT_ALG_HANDLE aes=nullptr;
    st=BCryptOpenAlgorithmProvider(&aes, BCRYPT_AES_ALGORITHM, nullptr, 0);
    printf("open aes: %08lx\n",(unsigned long)st);
    WCHAR mode[]=L"CBC";
    st=BCryptSetProperty(aes, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_CBC, sizeof(BCRYPT_CHAIN_MODE_CBC), 0);
    printf("set cbc: %08lx\n",(unsigned long)st);
    unsigned char k16[16]={0}; BCRYPT_KEY_HANDLE kh=nullptr;
    st=BCryptGenerateSymmetricKey(aes,&kh,nullptr,0,k16,16,0);
    printf("genkey: %08lx\n",(unsigned long)st);
    if(st>=0){
        unsigned char iv[16]={0}, in[16]={0}, out[32]; ULONG wr=0;
        st=BCryptEncrypt(kh,in,16,nullptr,iv,16,out,32,&wr,0);
        printf("encrypt: %08lx wr=%lu out0=%02x\n",(unsigned long)st,(unsigned long)wr,out[0]);
        BCryptDestroyKey(kh);
    }
    return 0;
}
