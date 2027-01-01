#include "us_keyboard.h"
/* freestanding host test: no stdio; exit code = number of failures */
static int seen_unshift[256];
static int seen_shift[256];
int main(void){
  int fail=0, shift_count=0, i;
  for(i=0;i<256;i++){seen_unshift[i]=0;seen_shift[i]=0;}
  for(i=0x20;i<=0x7E;i++){
    us_key_usage_t u;
    if(!us_keyboard_map_ascii((uint8_t)i,&u)){fail++;continue;}
    if(u.modifier!=0 && u.modifier!=US_KEYBOARD_MOD_LSHIFT){fail++;}
    if(u.keycode<0x04||u.keycode>0x38){fail++;}
    if(u.modifier){shift_count++; if(seen_shift[u.keycode]){fail++;} seen_shift[u.keycode]=i;}
    else { if(seen_unshift[u.keycode]){fail++;} seen_unshift[u.keycode]=i;}
  }
  for(i=0;i<256;i++){ if(seen_shift[i] && !seen_unshift[i]){fail++;} }
  {
    struct t {int c,mod,key;} exp[]={{'a',0,0x04},{'z',0,0x1D},{'A',2,0x04},{'Z',2,0x1D},{'1',0,0x1E},{'!',2,0x1E},{'0',0,0x27},{')',2,0x27},{' ',0,0x2C},{'-',0,0x2D},{'_',2,0x2D},{'=',0,0x2E},{'+',2,0x2E},{'[',0,0x2F},{'{',2,0x2F},{']',0,0x30},{'}',2,0x30},{'\\',0,0x31},{'|',2,0x31},{';',0,0x33},{':',2,0x33},{'\'',0,0x34},{'"',2,0x34},{'`',0,0x35},{'~',2,0x35},{',',0,0x36},{'<',2,0x36},{'.',0,0x37},{'>',2,0x37},{'/',0,0x38},{'?',2,0x38}};
    us_key_usage_t u; unsigned k;
    for(k=0;k<sizeof(exp)/sizeof(exp[0]);k++){ if(!us_keyboard_map_ascii((uint8_t)exp[k].c,&u)||u.modifier!=exp[k].mod||u.keycode!=exp[k].key){fail++;} }
  }
  if(US_KEYBOARD_KEY_TAB!=0x2B||US_KEYBOARD_KEY_ENTER!=0x28){fail++;}
  { us_key_usage_t u; if(us_keyboard_map_ascii(0x1F,&u)||us_keyboard_map_ascii(0x7F,&u)||us_keyboard_map_ascii(0x00,&u)){fail++;} if(!us_keyboard_map_ascii(0x41,0)){fail++;} if(us_keyboard_map_ascii(0x01,0)){fail++;} }
  if(shift_count!=58){fail++;}
  return fail;
}