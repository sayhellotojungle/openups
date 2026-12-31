#include "i18n.h"
#include "i18n_strings_en.h"
#include "i18n_strings_zh.h"
#include <nvs.h>
#include <iterator>

std::atomic<Language> I18n::currentLang_{LANG_ZH};

void I18n::loadLanguage() {
    nvs_handle_t h;
    if (nvs_open("ups_config",NVS_READONLY,&h)!=ESP_OK) return;
    uint8_t id;
    if (nvs_get_u8(h,"lang",&id)==ESP_OK && id<LANG_COUNT) currentLang_=Language(id);
    nvs_close(h);
}
void I18n::setLanguage(Language id) {
    if (unsigned(id)>=LANG_COUNT || id==currentLang_) return;
    nvs_handle_t h;
    if (nvs_open("ups_config",NVS_READWRITE,&h)!=ESP_OK) return;
    if (nvs_set_u8(h,"lang",id)==ESP_OK && nvs_commit(h)==ESP_OK) currentLang_=id;
    nvs_close(h);
}
Language I18n::getCurrentLang() { return currentLang_; }
const char *I18n::getLangCode() { return currentLang_==LANG_EN ? "en" : "zh"; }
const char *I18n::get(StrId id) {
    static_assert(std::size(strings_en_)==STR_COUNT && std::size(strings_zh_)==STR_COUNT);
    if (unsigned(id)>=STR_COUNT) return "";
    return currentLang_==LANG_EN ? strings_en_[id] : strings_zh_[id];
}
