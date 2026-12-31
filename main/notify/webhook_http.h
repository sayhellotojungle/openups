#pragma once
#include "webhook_types.h"
#include <string>

namespace notify {
struct Response {
    int code = 0;
    std::string message;
    bool deferred = false;
    bool fatal = false;   // 确定性本地错误（模板/URL 非法）：重试不可能自愈，直接判死
    bool ok() const { return code >= 200 && code < 300; }
};
bool online();
Response send(const WebhookQueueItem_t &, const WebhookEndpoint_t &, const WebhookTelemetry_t &);
}
