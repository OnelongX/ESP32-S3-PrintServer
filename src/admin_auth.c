#include "admin_auth.h"
#include "wifi_setup_form.h"
#include "airprint.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs.h"
#include "psa/crypto.h"
#include <pthread.h>
#include <string.h>

#define ADMIN_NS "lan_admin"
#define ADMIN_KEY "password_v1"
#define ADMIN_ROUNDS 100000
#define SESSION_AGE_US (8LL * 60 * 60 * 1000000)
#define SESSION_COUNT 4

typedef struct { unsigned char salt[16], hash[32]; } admin_record_t;
typedef struct { char token[65]; int64_t expires; } session_t;
static admin_record_t s_record;
static session_t s_sessions[SESSION_COUNT];
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static admin_state_t s_state = ADMIN_ERROR;
static int64_t s_next_attempt;
static pthread_mutex_t s_kdf = PTHREAD_MUTEX_INITIALIZER;
static int find_session(const char *session, int64_t now);

void admin_random(char *out, unsigned bytes)
{
    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < bytes; ++i) {
        unsigned v = esp_random();
        *out++ = hex[(v >> 4) & 15];
        *out++ = hex[v & 15];
    }
    *out = 0;
}

bool admin_password_valid(const char *password)
{
    return wifi_setup_ap_password_valid(password) && strlen(password) >= 16;
}

static bool derive(const char *password, const unsigned char salt[16], unsigned char out[32])
{
    psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;
    bool ok = psa_crypto_init() == PSA_SUCCESS &&
        psa_key_derivation_setup(&op, PSA_ALG_PBKDF2_HMAC(PSA_ALG_SHA_256)) == PSA_SUCCESS &&
        psa_key_derivation_input_integer(&op, PSA_KEY_DERIVATION_INPUT_COST, ADMIN_ROUNDS) == PSA_SUCCESS &&
        psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT, salt, 16) == PSA_SUCCESS &&
        psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_PASSWORD,
                                       (const unsigned char *)password, strlen(password)) == PSA_SUCCESS &&
        psa_key_derivation_output_bytes(&op, out, 32) == PSA_SUCCESS;
    psa_key_derivation_abort(&op);
    return ok;
}

admin_state_t admin_init(void)
{
    pthread_mutex_lock(&s_lock);
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(ADMIN_NS, NVS_READONLY, &nvs);
    size_t size = sizeof(s_record);
    if (err == ESP_OK) {
        err = nvs_get_blob(nvs, ADMIN_KEY, &s_record, &size);
        nvs_close(nvs);
    }
    s_state = err == ESP_ERR_NVS_NOT_FOUND ? ADMIN_OPEN :
              err == ESP_OK && size == sizeof(s_record) ? ADMIN_LOCKED : ADMIN_ERROR;
    wifi_setup_clear(s_sessions, sizeof(s_sessions));
    s_next_attempt = 0;
    admin_state_t state = s_state;
    pthread_mutex_unlock(&s_lock);
    return state;
}

admin_state_t admin_state(void)
{
    pthread_mutex_lock(&s_lock);
    admin_state_t state = s_state;
    pthread_mutex_unlock(&s_lock);
    return state;
}

esp_err_t admin_set_password(const char *password, const char *session)
{
    if (!admin_password_valid(password)) return ESP_ERR_INVALID_ARG;
    if (pthread_mutex_trylock(&s_kdf)) return ESP_ERR_TIMEOUT;
    admin_record_t record;
    esp_fill_random(record.salt, sizeof(record.salt));
    if (!derive(password, record.salt, record.hash)) {
        wifi_setup_clear(&record, sizeof(record));
        pthread_mutex_unlock(&s_kdf);
        return ESP_FAIL;
    }
    pthread_mutex_lock(&s_lock);
    if (session && (s_state != ADMIN_LOCKED || find_session(session, esp_timer_get_time()) < 0)) {
        wifi_setup_clear(&record, sizeof(record));
        pthread_mutex_unlock(&s_lock);
        pthread_mutex_unlock(&s_kdf);
        return ESP_ERR_INVALID_STATE;
    }
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(ADMIN_NS, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_blob(nvs, ADMIN_KEY, &record, sizeof(record));
        if (err == ESP_OK) err = nvs_commit(nvs);
        nvs_close(nvs);
        // A failed commit is ambiguous: do not continue with stale credentials.
        if (err != ESP_OK) s_state = ADMIN_ERROR;
    }
    if (err == ESP_OK) { s_record = record; s_state = ADMIN_LOCKED; }
    if (err == ESP_OK || s_state == ADMIN_ERROR) wifi_setup_clear(s_sessions, sizeof(s_sessions));
    wifi_setup_clear(&record, sizeof(record));
    pthread_mutex_unlock(&s_lock);
    pthread_mutex_unlock(&s_kdf);
    return err;
}

static int find_session(const char *session, int64_t now)
{
    if (!session || strlen(session) != 64) return -1;
    for (int i = 0; i < SESSION_COUNT; ++i)
        if (s_sessions[i].expires > now && airprint_token_matches(s_sessions[i].token, session)) return i;
    return -1;
}

bool admin_session_valid(const char *session)
{
    pthread_mutex_lock(&s_lock);
    bool valid = s_state == ADMIN_LOCKED && find_session(session, esp_timer_get_time()) >= 0;
    pthread_mutex_unlock(&s_lock);
    return valid;
}

void admin_logout(const char *session)
{
    pthread_mutex_lock(&s_lock);
    int i = find_session(session, esp_timer_get_time());
    if (i >= 0) wifi_setup_clear(&s_sessions[i], sizeof(s_sessions[i]));
    pthread_mutex_unlock(&s_lock);
}

esp_err_t admin_login(const char *password, char session[65])
{
    pthread_mutex_lock(&s_lock);
    int64_t now = esp_timer_get_time();
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (s_state != ADMIN_LOCKED) goto done;
    if (now < s_next_attempt) { err = ESP_ERR_TIMEOUT; goto done; }
    // Deny parallel derivations without holding a lock over the slow KDF.
    if (pthread_mutex_trylock(&s_kdf)) { err = ESP_ERR_TIMEOUT; goto done; }
    s_next_attempt = INT64_MAX;
    admin_record_t record = s_record;
    pthread_mutex_unlock(&s_lock);
    unsigned char hash[32] = {0};
    bool ok = admin_password_valid(password) && derive(password, record.salt, hash);
    unsigned diff = 0;
    for (unsigned i = 0; i < sizeof(hash); ++i) diff |= hash[i] ^ record.hash[i];
    wifi_setup_clear(hash, sizeof(hash));
    pthread_mutex_lock(&s_lock);
    now = esp_timer_get_time();
    s_next_attempt = now + 3000000;
    if (ok && !diff && s_state == ADMIN_LOCKED && !memcmp(&record, &s_record, sizeof(record))) {
        int slot = 0;
        for (int i = 1; i < SESSION_COUNT; ++i)
            if (s_sessions[i].expires < s_sessions[slot].expires) slot = i;
        admin_random(s_sessions[slot].token, 32);
        s_sessions[slot].expires = now + SESSION_AGE_US;
        memcpy(session, s_sessions[slot].token, 65);
        err = ESP_OK;
    } else err = ESP_ERR_INVALID_ARG;
    wifi_setup_clear(&record, sizeof(record));
    pthread_mutex_unlock(&s_kdf);
done:
    pthread_mutex_unlock(&s_lock);
    return err;
}
