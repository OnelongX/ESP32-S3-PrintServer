#include "printer_fw_online.h"
#ifdef PRINTER_FW_ONLINE_HOST_TEST
#include "printer_fw_online_platform.h"
#else
#include "esp_http_client.h"
#include "esp_timer.h"
#include "nvs.h"
#endif
#define DOWNLOAD_TIMEOUT_US (45 * INT64_C(1000000))
const char *printer_fw_source(uint16_t vid, uint16_t pid)
{
    if (!printer_fw_profile(vid,pid)) return NULL;
    switch (pid) {
    case 0x4117: return "http://oleg.wl500g.info/hplj/sihp1018.dl";
    case 0x2b17: return "http://oleg.wl500g.info/hplj/sihp1020.dl";
    default: return NULL;
    }
}
const char *printer_fw_download(const printer_fw_profile_t *p, uint8_t *data,
                               printer_fw_progress_t progress, void *arg)
{
    // Accept only the policy-owned profile, not a caller-defined size/source.
    if (!p || p!=printer_fw_profile(0x03f0,p->pid) || !data || !progress)
        return "firmware model not reviewed";
    const char *url=printer_fw_source(0x03f0,p->pid);
    if (!url) return "firmware model not reviewed";
    int64_t deadline=esp_timer_get_time()+DOWNLOAD_TIMEOUT_US;
    if (!progress(0,p->length,arg)) return "download canceled";
    esp_http_client_config_t config={
        .url=url, .timeout_ms=5000, .buffer_size=1024, .buffer_size_tx=512,
        .disable_auto_redirect=true, .keep_alive_enable=false,
    };
    esp_http_client_handle_t client=esp_http_client_init(&config);
    if (!client) return "download client allocation failed";
    const char *error="download connection failed";
    if (esp_http_client_open(client,0)!=ESP_OK) goto done;
    int64_t length=esp_http_client_fetch_headers(client);
    if (length<0) { error="download headers failed"; goto done; }
    if (esp_http_client_get_status_code(client)!=200) { error="download HTTP status rejected (redirects disabled)"; goto done; }
    if (!esp_http_client_is_chunked_response(client) && (length<0 || (uint64_t)length!=p->length)) { error="download length does not match selected model"; goto done; }
    size_t got=0;
    for (;;) {
        if (esp_timer_get_time()>=deadline) { error="download timed out"; break; }
        if (!progress(got,p->length,arg)) { error="download canceled"; break; }
        char extra;
        size_t want=p->length-got;
        if (want>4096) want=4096;
        int n=esp_http_client_read(client,got<p->length?(char*)data+got:&extra,(int)(want?want:1));
        if (n<0) { error="download read failed"; break; }
        if (!n) {
            error=got==p->length && esp_http_client_is_complete_data_received(client)?NULL:"download incomplete";
            break;
        }
        if ((size_t)n>p->length-got || (size_t)n>want) { error="download oversized"; break; }
        got+=(size_t)n;
    }
    if (!error && esp_timer_get_time()>=deadline) error="download timed out";
    if (!error && !progress(p->length,p->length,arg)) error="download canceled";
done:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return error;
}
bool printer_fw_auto_load(void)
{
    nvs_handle_t h;
    if (nvs_open("printer_fw_auto",NVS_READONLY,&h)!=ESP_OK) return false;
    uint8_t value=0;
    bool enabled=nvs_get_u8(h,"enabled",&value)==ESP_OK && value==1;
    nvs_close(h);
    return enabled;
}
bool printer_fw_auto_save(bool enabled)
{
    nvs_handle_t h;
    if (nvs_open("printer_fw_auto",NVS_READWRITE,&h)!=ESP_OK) return false;
    bool ok=nvs_set_u8(h,"enabled",enabled?1:0)==ESP_OK && nvs_commit(h)==ESP_OK;
    nvs_close(h);
    return ok;
}
