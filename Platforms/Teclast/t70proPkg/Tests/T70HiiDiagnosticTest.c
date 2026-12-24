// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#define STATIC static
#define CONST const
#define VOID void
#define MIN(a,b) ((a)<(b)?(a):(b))
typedef uint8_t UINT8, BOOLEAN;
typedef uint16_t CHAR16, UINT16, EFI_STRING_ID;
typedef uint32_t UINT32;
typedef uint64_t UINT64, EFI_STATUS;
typedef size_t UINTN;
typedef struct { UINT32 Data1; UINT16 Data2, Data3; UINT8 Data4[8]; } EFI_GUID;
typedef void *EFI_HII_HANDLE;
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#define EFI_SUCCESS ((EFI_STATUS)0)
#define EFI_NOT_FOUND ((EFI_STATUS)0x800000000000000eULL)
#define EFI_OUT_OF_RESOURCES ((EFI_STATUS)0x8000000000000009ULL)
#define EFI_ERROR(Status) (((EFI_STATUS)(Status) >> 63) != 0)
#define EFI_VARIABLE_NON_VOLATILE 0x00000001U
#define EFI_VARIABLE_BOOTSERVICE_ACCESS 0x00000002U
#define EFI_VARIABLE_RUNTIME_ACCESS 0x00000004U
#define EFI_IFR_FLAG_CALLBACK 0x04U
typedef EFI_STATUS (*TEST_GET_VARIABLE)(CHAR16 *,EFI_GUID *,UINT32 *,UINTN *,VOID *);
typedef EFI_STATUS (*TEST_SET_VARIABLE)(CHAR16 *,EFI_GUID *,UINT32,UINTN,VOID *);
typedef struct { TEST_GET_VARIABLE GetVariable; TEST_SET_VARIABLE SetVariable; } EFI_RUNTIME_SERVICES;
#ifndef T70_DISABLE_MODEM
static EFI_STATUS MockGetVariable(CHAR16 *,EFI_GUID *,UINT32 *,UINTN *,VOID *);
static EFI_STATUS MockSetVariable(CHAR16 *,EFI_GUID *,UINT32,UINTN,VOID *);
static EFI_RUNTIME_SERVICES RuntimeServices;
static EFI_RUNTIME_SERVICES *gRT=&RuntimeServices;
static UINTN UnicodeSPrint(CHAR16 *,UINTN,CONST CHAR16 *,...);
static VOID *HiiCreateActionOpCode(VOID *,UINT16,EFI_STRING_ID,EFI_STRING_ID,UINT8,UINT16);
#endif
#define ZeroMem(p,n) memset(p,0,n)
static unsigned Bad,Torn,SequenceReads,Sets,Creates,Allocated,FailSet,FailCreate,Actions,FailAction;
static UINT16 LastActionQuestion;
static UINT8 LastActionFlags;
static UINT32 Values[5]={3,1,2,7,0};
static CHAR16 Strings[16][96];
static UINT64 MmioRead64(UINTN a) {
 if(a==0x43F7F000)return Bad==1?0:0x0000000148303754ULL;
 assert(a==0x43F7F800);return Bad==2?0:0x000000074C443754ULL;
}
static UINT32 MmioRead32(UINTN a) {
 if(a==0x43F7F808)return Bad==3?0:0x43F7F060;
 if(a==0x43F7F80C)return Bad==4?1:0;
 if(a==0x43F7F814)return 4+(Torn && SequenceReads++!=0);
 UINTN offsets[]={0x818,0x81c,0x82c,0x840,0x844};
 for(unsigned i=0;i<5;i++)if(a==0x43F7F000+offsets[i])return Values[i];
 assert(0);return 0;
}
static void MemoryFence(void) {}
static EFI_STRING_ID HiiSetString(EFI_HII_HANDLE h,EFI_STRING_ID id,CHAR16 *s,void *lang) {
 assert(h && !lang);Sets++;if(Sets==FailSet)return 0;
 if(!id)id=++Allocated;assert(id<=15);
 UINTN i=0;do{assert(i<96);Strings[id][i]=s[i];}while(s[i++]);return id;
}
static void *HiiCreateTextOpCode(void *h,EFI_STRING_ID prompt,EFI_STRING_ID help,EFI_STRING_ID text) {
 assert(h && prompt && !help && !text);Creates++;
 return Creates==FailCreate?NULL:h;
}
#ifndef T70_DISABLE_MODEM
static VOID *HiiCreateActionOpCode(VOID *h,UINT16 question,EFI_STRING_ID prompt,
                                   EFI_STRING_ID help,UINT8 flags,UINT16 config) {
 assert(h && prompt && help && config==0);
 Actions++; LastActionQuestion=question; LastActionFlags=flags;
 return Actions==FailAction?NULL:h;
}
static UINTN Copy16(CHAR16 *dst,UINTN capacity,UINTN at,const CHAR16 *src) {
 while (*src && at+1<capacity) dst[at++]=*src++;
 if (at<capacity) dst[at]=0;
 return at;
}
static UINTN UnicodeSPrint(CHAR16 *dst,UINTN bytes,CONST CHAR16 *format,...) {
 const CHAR16 expected[]=L"LTE radio: %s (press Enter to toggle)";
 UINTN i=0;while(format[i]&&expected[i]&&format[i]==expected[i])i++;
 assert(!format[i]&&!expected[i]);
 va_list args;va_start(args,format);const CHAR16 *state=va_arg(args,const CHAR16 *);va_end(args);
 UINTN capacity=bytes/sizeof(CHAR16);
 UINTN at=Copy16(dst,capacity,0,L"LTE radio: ");
 at=Copy16(dst,capacity,at,state);
 return Copy16(dst,capacity,at,L" (press Enter to toggle)");
}
#endif
#include "../../../../Mu_Basecore/MdeModulePkg/Application/UiApp/T70BootDiagnostic.h"
static void Reset(void);
static void CheckText(unsigned,const CHAR16 *);

#ifndef T70_DISABLE_MODEM
static BOOLEAN VariablePresent;
static EFI_STATUS VariableGetStatus=EFI_NOT_FOUND,VariableSetStatus=EFI_SUCCESS;
static UINT8 VariableValue,LastVariableWritten;
static UINTN VariableLength=sizeof(UINT8),VariableGetCalls,VariableSetCalls;
static UINT32 VariableAttributes,VariableSetAttributes;
static EFI_STATUS MockGetVariable(CHAR16 *name,EFI_GUID *guid,UINT32 *attributes,UINTN *size,VOID *data) {
 const CHAR16 expected[]=L"T70ModemRadioOn";UINTN i=0;
 while(name[i]&&expected[i]&&name[i]==expected[i])i++;
 assert(!name[i]&&!expected[i]&&memcmp(guid,&gT70ModemRadioPolicyGuid,sizeof(EFI_GUID))==0);
 assert(attributes&&size&&data);VariableGetCalls++;
 if(VariableGetStatus!=EFI_SUCCESS)return VariableGetStatus;
 if(!VariablePresent)return EFI_NOT_FOUND;
 UINTN capacity=*size;*size=VariableLength;*attributes=VariableAttributes;
 if(capacity<VariableLength)return EFI_OUT_OF_RESOURCES;
 memcpy(data,&VariableValue,VariableLength);return EFI_SUCCESS;
}
static EFI_STATUS MockSetVariable(CHAR16 *name,EFI_GUID *guid,UINT32 attributes,UINTN size,VOID *data) {
 const CHAR16 expected[]=L"T70ModemRadioOn";UINTN i=0;
 while(name[i]&&expected[i]&&name[i]==expected[i])i++;
 assert(!name[i]&&!expected[i]&&memcmp(guid,&gT70ModemRadioPolicyGuid,sizeof(EFI_GUID))==0);
 assert(size==sizeof(UINT8)&&data);VariableSetCalls++;VariableSetAttributes=attributes;
 LastVariableWritten=*(UINT8 *)data;
 if(VariableSetStatus==EFI_SUCCESS){VariablePresent=TRUE;VariableLength=size;VariableValue=LastVariableWritten;VariableAttributes=attributes;}
 return VariableSetStatus;
}
static void TestModemRadio(void) {
 const UINT32 expected=EFI_VARIABLE_NON_VOLATILE|EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS;
 RuntimeServices.GetVariable=MockGetVariable;RuntimeServices.SetVariable=MockSetVariable;
 VariablePresent=FALSE;VariableGetStatus=EFI_SUCCESS;VariableGetCalls=0;
 assert(ReadT70ModemRadio()==T70_MODEM_RADIO_ON&&VariableGetCalls==1);
 VariablePresent=TRUE;VariableLength=1;VariableValue=T70_MODEM_RADIO_OFF;VariableAttributes=expected;
 assert(ReadT70ModemRadio()==T70_MODEM_RADIO_OFF);
 VariableValue=T70_MODEM_RADIO_ON;assert(ReadT70ModemRadio()==T70_MODEM_RADIO_ON);
 VariableValue=2;assert(ReadT70ModemRadio()==T70_MODEM_RADIO_ON);
 VariableValue=T70_MODEM_RADIO_OFF;VariableLength=2;assert(ReadT70ModemRadio()==T70_MODEM_RADIO_ON);
 VariableLength=1;VariableGetStatus=EFI_OUT_OF_RESOURCES;assert(ReadT70ModemRadio()==T70_MODEM_RADIO_ON);
 VariableGetStatus=EFI_SUCCESS;VariableSetStatus=EFI_SUCCESS;VariableSetCalls=0;
 assert(SetT70ModemRadio(T70_MODEM_RADIO_OFF)==EFI_SUCCESS&&VariableValue==T70_MODEM_RADIO_OFF);
 assert(VariableSetCalls==1&&VariableSetAttributes==expected&&LastVariableWritten==T70_MODEM_RADIO_OFF);
 VariableSetStatus=EFI_OUT_OF_RESOURCES;
 assert(SetT70ModemRadio(T70_MODEM_RADIO_ON)==EFI_OUT_OF_RESOURCES&&VariableValue==T70_MODEM_RADIO_OFF);
 FailAction=0;Actions=Sets=Creates=Allocated=0;memset(Strings,0,sizeof(Strings));
 AppendT70ModemRadioSetting((void *)1,(void *)2);
 assert(Sets==2&&Actions==1&&Allocated==2);
 assert(LastActionQuestion==T70_MODEM_RADIO_QUESTION_ID&&LastActionFlags==EFI_IFR_FLAG_CALLBACK);
 CheckText(1,L"LTE radio: Off (press Enter to toggle)");
 CheckText(2,L"Controls LTE RF when Windows MtkMdm starts.");
 FailAction=1;Actions=Sets=Creates=Allocated=0;memset(Strings,0,sizeof(Strings));
 VariableValue=T70_MODEM_RADIO_ON;AppendT70ModemRadioSetting((void *)1,(void *)2);
 assert(Actions==1&&LastActionQuestion==T70_MODEM_RADIO_QUESTION_ID);
 CheckText(1,L"LTE radio: On (press Enter to toggle)");
}
#endif
static void Reset(void){Bad=Torn=SequenceReads=Sets=Creates=Allocated=FailSet=FailCreate=Actions=FailAction=0;LastActionQuestion=LastActionFlags=0;ResetT70DiagnosticStrings();memset(Strings,0,sizeof Strings);}
static void CheckText(unsigned id,const CHAR16 *expected) {
 UINTN i=0;do{assert(Strings[id][i]==expected[i]);}while(expected[i++]);
}
int main(void) {
 Reset();AppendT70BootDiagnostic(NULL,(void*)2);AppendT70BootDiagnostic((void*)1,NULL);assert(!Sets&&!Creates);
 for(Bad=1;Bad<=4;Bad++){AppendT70BootDiagnostic((void*)1,(void*)2);assert(!Sets&&!Creates);}Bad=0;
 Torn=1;AppendT70BootDiagnostic((void*)1,(void*)2);assert(!Sets&&!Creates);Torn=0;
 AppendT70BootDiagnostic((void*)1,(void*)2);assert(Sets==6&&Creates==6&&Allocated==6);
 CheckText(1,L"T70 D1 (snapshot)");CheckText(2,L"I=0003");CheckText(3,L"O=0001");
 CheckText(4,L"F=0002");CheckText(5,L"P=00000007");CheckText(6,L"E=00000000");
 for(unsigned repeat=0;repeat<10;repeat++){AppendT70BootDiagnostic((void*)1,(void*)2);assert(Allocated==6);}
 Values[0]=0x10000;Values[3]=4;Values[4]=0x10001;
 AppendT70BootDiagnostic((void*)1,(void*)2);CheckText(2,L"I=FFFF");CheckText(5,L"P=00000004");CheckText(6,L"E=00010001");
 for(unsigned failure=1;failure<=6;failure++){
  Reset();FailSet=failure;AppendT70BootDiagnostic((void*)1,(void*)2);assert(!Creates);
  FailSet=0;AppendT70BootDiagnostic((void*)1,(void*)2);assert(Creates==6&&Allocated==6);
  Reset();FailCreate=failure;AppendT70BootDiagnostic((void*)1,(void*)2);assert(Creates==failure&&Allocated==6);
 }
 Reset();for(unsigned i=0;i<6;i++)assert(mT70DiagnosticTokens[i]==0);
 #ifndef T70_DISABLE_MODEM
 TestModemRadio();
#endif
 puts("T70 HII diagnostics and LTE policy mock checks passed");return 0;
}
