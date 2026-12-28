#pragma once
#include "identity.h"
#include "drivers/known.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "esp_random.h"
#include "nvs.h"
static const char apname[]="OnePrintHP-Setup";
static const char *reset_name(void){
 switch(esp_reset_reason()){
 case ESP_RST_POWERON:return "上电";
 case ESP_RST_EXT:return "外部复位";
 case ESP_RST_SW:return "软件重启";
 case ESP_RST_PANIC:return "程序异常，请记录版本和操作";
 case ESP_RST_WDT:case ESP_RST_TASK_WDT:case ESP_RST_INT_WDT:return "看门狗超时";
 case ESP_RST_BROWNOUT:return "检测到欠压，请检查供电和数据线";
 case ESP_RST_USB:return "USB 复位";
 default:return "其他复位";
 }
}
static void diagnostics(cJSON *res,const char *phase,unsigned why){
 usb_report_t d;get_report(&d);
 cJSON *o=cJSON_AddObjectToObject(res,"diagnostics");
 if(!o)return;
 char pair[16]="";
 if(d.vendor||d.product)snprintf(pair,sizeof pair,"%04X:%04X",d.vendor,d.product);
 cJSON_AddStringToObject(o,"version",esp_app_get_description()->version);
 cJSON_AddStringToObject(o,"reset",reset_name());
 cJSON_AddNumberToObject(o,"resetCode",esp_reset_reason());
 cJSON_AddNumberToObject(o,"uptime",esp_timer_get_time()/1000000);
 cJSON_AddNumberToObject(o,"internalMinKB",heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)/1024);
 cJSON_AddNumberToObject(o,"psramKB",heap_caps_get_free_size(MALLOC_CAP_SPIRAM)/1024);
 cJSON_AddStringToObject(o,"network",phase);
 cJSON_AddNumberToObject(o,"wifiReason",why);
 cJSON_AddStringToObject(o,"stage",d.stage?d.stage:"等待 USB 服务启动");
 cJSON_AddStringToObject(o,"usb",pair);
 cJSON_AddStringToObject(o,"manufacturer",d.id.make);
 cJSON_AddStringToObject(o,"model",d.id.model);
 cJSON_AddStringToObject(o,"commands",d.id.commands);
 cJSON_AddNumberToObject(o,"interface",d.iface);
 cJSON_AddNumberToObject(o,"usbProtocol",d.proto);
 cJSON_AddNumberToObject(o,"bulkOut",d.out);
 cJSON_AddNumberToObject(o,"bulkIn",d.in);
 cJSON_AddBoolToObject(o,"driverMatch",supported(&d));
 const driver_entry_t *de=driver_lookup(driver_for(d.vendor,d.product));
 cJSON_AddStringToObject(o,"driver",de?de->key:"");
 cJSON_AddStringToObject(o,"installed",hp_installed_key());
 cJSON_AddStringToObject(o,"ramInstalled",hp_ram_key());
 const known_model_t *km=known_match(d.vendor,d.product,d.id.make,d.id.model);
 cJSON_AddStringToObject(o,"knownBrand",km?km->brand:"");
 cJSON_AddStringToObject(o,"knownModel",km?km->model:"");
 cJSON_AddStringToObject(o,"printLanguage",km?km->proto:known_proto_from_cmd(d.id.commands));
 cJSON_AddStringToObject(o,"support",km?(km->status==MODEL_SUPPORTED&&!de?"疑似匹配，USB ID 未适配":de&&de->id!=DRIVER_HP1020?"实验性支持":known_status_text(km->status)):((d.vendor||d.product)?"未收录":""));
 cJSON_AddBoolToObject(o,"runtimeStored",de&&de->needs_fw&&hp_installed(de->id));
 cJSON_AddBoolToObject(o,"fwver",d.id.started);
}
