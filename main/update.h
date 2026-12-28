#pragma once
#include "esp_ota_ops.h"
#include "esp_app_format.h"
#include <stdatomic.h>
#include "ota_verify.h"

extern bool maintenance_begin(void);
extern void maintenance_end(void);

static bool exact(httpd_req_t *r,uint8_t *p,size_t n,int64_t deadline){
 while(n){
  if(esp_timer_get_time()>deadline)return false;
  int k=httpd_req_recv(r,(char*)p,n);
  if(k<=0)return false;
  p+=k;n-=k;
 }
 return true;
}
static esp_err_t update(httpd_req_t *r){
 // The same signed-image policy applies over the AP and LAN.
 // Source interface never substitutes for signature and image checks.
 const esp_partition_t *slot=esp_ota_get_next_update_partition(NULL);
 if(!slot||r->content_len<OTA_SIGNED_PREFIX+1024||r->content_len>OTA_SIGNED_PREFIX+slot->size)
  return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"invalid OTA layout or size");
 if(!maintenance_begin())return resp(r,"打印或启动任务尚未完成，请稍后再试");
 bool success=false;esp_ota_handle_t handle=0;
 uint8_t header[OTA_SIGNED_PREFIX],*buf=heap_caps_malloc(4096,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
 size_t left=r->content_len-OTA_SIGNED_PREFIX;
 psa_hash_operation_t ctx=PSA_HASH_OPERATION_INIT;
 const char *msg="签名或目标机型不符，保留当前版本";
 int64_t deadline=esp_timer_get_time()+180000000;
 if(!buf||!exact(r,header,sizeof header,deadline)||!authorized(header,left)||
    !exact(r,buf,1024,deadline)||!image_target_ex(buf,header,true,NULL,0))goto done;
 msg="升级中断或校验失败，保留当前版本";
 if(psa_hash_setup(&ctx,PSA_ALG_SHA_256)!=PSA_SUCCESS||esp_ota_begin(slot,OTA_WITH_SEQUENTIAL_WRITES,&handle)!=ESP_OK)goto done;
 for(size_t n=1024;;){
  if(!ota_chunk(&ctx,buf,n,left,header)||esp_ota_write(handle,buf,n)!=ESP_OK)goto done;
  left-=n;if(!left)break;
  n=left>4096?4096:left;
  if(!exact(r,buf,n,deadline))goto done;
 }
 if(!ota_digest_ok(&ctx,header))goto done;
 esp_err_t e=esp_ota_end(handle);handle=0;
 if(e!=ESP_OK||!ota_slot_ok(slot,r->content_len-OTA_SIGNED_PREFIX,header)||esp_ota_set_boot_partition(slot)!=ESP_OK)goto done;
 success=true;msg="已校验，正在重启。请重新连接，刷新后核对版本和分区。";
done:
 if(handle)esp_ota_abort(handle);
 free(buf);psa_hash_abort(&ctx);
 if(!success)maintenance_end();

 httpd_resp_set_hdr(r,"Connection","close");
 esp_err_t result=resp(r,msg);
 if(success){vTaskDelay(pdMS_TO_TICKS(900));esp_restart();}
 return result;
}
static void confirm_start(bool live){
 const esp_partition_t *current=esp_ota_get_running_partition();
 esp_ota_img_states_t st;
 if(current&&esp_ota_get_state_partition(current,&st)==ESP_OK&&st==ESP_OTA_IMG_PENDING_VERIFY){
  esp_netif_ip_info_t ip={0};
  bool good=live&&status()!=4&&heap_caps_get_total_size(MALLOC_CAP_SPIRAM)>=7*1024*1024&&
            esp_netif_get_ip_info(ap,&ip)==ESP_OK&&ip.ip.addr!=0;
  if(good&&esp_ota_mark_app_valid_cancel_rollback()==ESP_OK)return;
  esp_ota_mark_app_invalid_rollback_and_reboot();
  esp_restart();
 }
}
