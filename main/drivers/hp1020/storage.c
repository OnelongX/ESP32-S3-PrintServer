// Runtime data is supplied by the owner. It is not part of the application.
// Larger images live only in PSRAM. Never write beyond the existing hpdata slot.
#include "identity.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "mbedtls/sha256.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stdatomic.h>
static SemaphoreHandle_t storage_lock;
static uint8_t *cached;
static _Atomic(driver_id_t) cached_id=DRIVER_NONE;
// A separate volatile slot keeps preloading a large P-series image from
// evicting the flash-backed image while the bridge is running.
static uint8_t *ram_image;
static _Atomic(driver_id_t) ram_id=DRIVER_NONE;
static const esp_partition_t *slot(void){
 return esp_partition_find_first(ESP_PARTITION_TYPE_DATA,0x40,"hpdata");
}
static bool valid(driver_id_t id,const uint8_t *data,size_t n){
 const driver_entry_t *e=driver_lookup(id);
 if(!e||!e->needs_fw||n!=e->fw_bytes)return false;
 uint8_t out[32];
 return !mbedtls_sha256(data,n,out,0)&&!memcmp(out,e->fw_sha,32);
}
static bool load(void){
 const esp_partition_t *p=slot();
 if(!p)return false;
 for(unsigned i=0;i<DRIVER_COUNT;i++){
  const driver_entry_t *e=&driver_table[i];
  if(!e->needs_fw||e->fw_bytes>p->size)continue;
  uint8_t *b=heap_caps_malloc(e->fw_bytes,MALLOC_CAP_SPIRAM);
  if(!b)return false;
  if(esp_partition_read(p,0,b,e->fw_bytes)==ESP_OK&&valid(e->id,b,e->fw_bytes)){
   cached=b;cached_id=e->id;return true;
  }
  free(b);
 }
 return false;
}
void hp_init(void){
 storage_lock=xSemaphoreCreateMutex();
 ESP_ERROR_CHECK(storage_lock?ESP_OK:ESP_ERR_NO_MEM);
 load();
}
// USB owns a bounded copy. A concurrent model change cannot invalidate it.
uint8_t *hp_copy(driver_id_t id,size_t n){
 const driver_entry_t *e=driver_lookup(id);
 if(!e||!e->needs_fw||n!=e->fw_bytes)return NULL;
 xSemaphoreTake(storage_lock,portMAX_DELAY);
 const uint8_t *source=cached_id==id?cached:ram_id==id?ram_image:NULL;
 uint8_t *p=source?heap_caps_malloc(n,MALLOC_CAP_SPIRAM):NULL;
 if(p)memcpy(p,source,n);
 xSemaphoreGive(storage_lock);
 return p;
}
static bool write_slot(const esp_partition_t *p,const uint8_t *b,size_t n){
 if(n>p->size)return false;
 return esp_partition_erase_range(p,0,p->size)==ESP_OK&&esp_partition_write(p,0,b,n)==ESP_OK;
}
bool hp_ram_only(const driver_entry_t *e){
 const esp_partition_t *p=slot();
 return e&&p&&e->fw_bytes>p->size;
}
bool hp_store(driver_id_t id,const uint8_t *b,size_t n){
 const esp_partition_t *p=slot();
 if(!p||!valid(id,b,n))return false;
 xSemaphoreTake(storage_lock,portMAX_DELAY);
 bool ok=cached_id==id||ram_id==id;
 if(!ok){
  uint8_t *nb=heap_caps_malloc(n,MALLOC_CAP_SPIRAM);
  if(nb){
   memcpy(nb,b,n);
   if(n>p->size){
    free(ram_image);ram_image=nb;ram_id=id;ok=true;
   }else if(write_slot(p,nb,n)){
    free(cached);cached=nb;cached_id=id;ok=true;
   }else{
    free(nb);
    const driver_entry_t *old=driver_lookup(cached_id);
    if(old&&cached&&old->fw_bytes<=p->size&&!write_slot(p,cached,old->fw_bytes)){
     cached_id=DRIVER_NONE;free(cached);cached=NULL;
    }
   }
  }
 }
 xSemaphoreGive(storage_lock);
 return ok;
}
bool hp_installed(driver_id_t id){
 return id!=DRIVER_NONE&&(cached_id==id||ram_id==id);
}
bool hp_any_installed(void){return cached_id!=DRIVER_NONE||ram_id!=DRIVER_NONE;}
const char *hp_ram_key(void){
 const driver_entry_t *e=driver_lookup(ram_id);
 return e?e->key:"";
}
const char *hp_installed_key(void){
 const driver_entry_t *e=driver_lookup(cached_id);
 return e?e->key:"";
}
