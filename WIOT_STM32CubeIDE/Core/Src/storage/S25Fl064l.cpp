/** @file S25Fl064l.cpp @brief Explicit 4-byte read/program/erase commands; no chip erase or NV-register writes.
 * The command logic is the Arduino driver's, line for line; only the SPI/GPIO calls are HAL. */
#include "config/AppConfig.hpp"
#if APP_ENABLE_SPI_FLASH && APP_ROLE == APP_ROLE_SENSOR_NODE
#include "storage/S25Fl064l.hpp"
#include "main.h"
#include "platform/Stm32Platform.hpp"
namespace WiotStorage {
void S25Fl064l::select(){HAL_GPIO_WritePin(FLASH_CS_GPIO_Port,FLASH_CS_Pin,GPIO_PIN_RESET);}
void S25Fl064l::release(){HAL_GPIO_WritePin(FLASH_CS_GPIO_Port,FLASH_CS_Pin,GPIO_PIN_SET);}
uint8_t S25Fl064l::transfer(uint8_t value){
    uint8_t received=0xFF;
    // A stuck SPI peripheral reads as 0xFF: unknown JEDEC / busy, i.e. fail closed.
    if(HAL_SPI_TransmitReceive(&hspi1,&value,&received,1U,10U)!=HAL_OK)received=0xFF;
    return received;
}
void S25Fl064l::command(uint8_t c){select();transfer(c);release();}
uint8_t S25Fl064l::status(uint8_t c){select();transfer(c);const uint8_t r=transfer(0xFF);release();return r;}
void S25Fl064l::address(uint8_t c,uint32_t a){transfer(c);for(int i=3;i>=0;--i)transfer(uint8_t(a>>(8*i)));}
bool S25Fl064l::begin(){
    release();
    command(0xAB);Platform::delayUs(50);asleep_=false;
    select();transfer(0x9F);id_=0;for(unsigned i=0;i<3;++i)id_=(id_<<8)|transfer(0xFF);release();
    available_=id_==expected_;failed_=false;pending_=false;
    return available_ && !(status(0x05)&1U);
}
bool S25Fl064l::wake(){if(!available_||failed_)return false;if(asleep_){command(0xAB);Platform::delayUs(50);asleep_=false;}return true;}
bool S25Fl064l::sleep(){if(!available_||failed_||pending_)return false;if(!asleep_){command(0xB9);asleep_=true;}return true;}
bool S25Fl064l::read(uint32_t a,uint8_t* p,size_t n){
    if(!p||a>8388608U||n>8388608U-a||pending_||!wake())return false;
    select();address(0x13,a);while(n--)*p++=transfer(0xFF);release();return true;
}
bool S25Fl064l::writeEnabled(){
    if(pending_||!wake()||(status(0x05)&1U))return false;
    command(0x06);return (status(0x05)&2U)!=0;
}
bool S25Fl064l::program(uint32_t a,const uint8_t* p,size_t n){
    if(!p||!n||n>256U-(a&255U)||a>=8388608U||n>8388608U-a||!writeEnabled())return false;
    select();address(0x12,a);while(n--)transfer(*p++);release();
    pending_=true;started_=Platform::millis();timeout_=10;return true;
}
bool S25Fl064l::erase(uint32_t a){
    if((a&4095U)||a>=8388608U||!writeEnabled())return false;
    select();address(0x21,a);release();pending_=true;started_=Platform::millis();timeout_=1000;return true;
}
Poll S25Fl064l::poll(){
    if(failed_||!available_)return Poll::Failed;
    if(!pending_)return Poll::Ready;
    const uint8_t sr=status(0x05),err=status(0x07);
    if((err&0x60U)||((sr&1U)&&Platform::millis()-started_>=timeout_)){failed_=true;pending_=false;return Poll::Failed;}
    if(sr&1U)return Poll::Busy;
    pending_=false;return Poll::Ready;
}
}
#endif
