#pragma once
// Reassembles inbound MQTT messages from esp-mqtt's MQTT_EVENT_DATA chunks, with a hard cap.
//
// esp-mqtt hands over a message larger than its receive buffer in chunks, with the full length
// (from the broker) on the first. The old handler reserved that length up front: one large
// retained message on a subscribed topic was one allocation of whatever size the broker said,
// and with C++ exceptions off a failed reserve is an abort.
//
// Here a message over maxPayload, or with a topic over maxTopic, is dropped before anything is
// allocated, and the only allocation (for a message that arrives in more than one chunk) is a
// malloc: if it fails, the message is dropped. Not new (std::nothrow): with exceptions off,
// the toolchain's nothrow new calls the throwing new, whose failure aborts, so it never
// returns null on the device. A message that arrives whole (every device
// config and nearly every command) is passed straight through from esp-mqtt's own buffer
// with no copy at all.
//
// Neither topic nor payload is NUL-terminated: use the lengths.
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <memory>

class MqttInbound {
   public:
    enum class Result {
        Ready,    // topic()/payload() hold a whole message until the next feed() or release()
        Pending,  // more chunks to come
        Dropped,  // dropped at this chunk; reason() says why. Later chunks return Ignored.
        Ignored,  // a later chunk of a dropped message
    };

    MqttInbound(size_t maxPayload, size_t maxTopic) : maxPayload_(maxPayload), maxTopic_(maxTopic) {}
    ~MqttInbound() { release(); }
    MqttInbound(const MqttInbound&) = delete;
    MqttInbound& operator=(const MqttInbound&) = delete;

    // One MQTT_EVENT_DATA: topic is only set on the chunk at offset 0.
    Result feed(const char* topic, size_t topicLen, const char* data, size_t dataLen, size_t offset, size_t total) {
        if (offset == 0) {
            release();
            dropping_ = false;
            total_ = total;
            if (topicLen == 0 || topicLen > maxTopic_) return drop("topic too long");
            if (total > maxPayload_) return drop("payload too large");
            if (dataLen >= total) {  // whole: no copy
                topic_ = topic;
                topicLen_ = topicLen;
                payload_ = data;
                payloadLen_ = total;
                return Result::Ready;
            }
            buf_.reset(static_cast<char*>(std::malloc(topicLen + total)));
            if (!buf_) return drop("out of memory");
            std::memcpy(buf_.get(), topic, topicLen);
            topicLen_ = topicLen;
            got_ = 0;
        } else if (dropping_ || !buf_) {
            return Result::Ignored;
        }
        if (offset != got_ || dataLen > total_ - got_) {
            release();
            return drop("chunk out of order");
        }
        std::memcpy(buf_.get() + topicLen_ + got_, data, dataLen);
        got_ += dataLen;
        if (got_ < total_) return Result::Pending;
        topic_ = buf_.get();
        payload_ = buf_.get() + topicLen_;
        payloadLen_ = total_;
        return Result::Ready;
    }

    const char* topic() const { return topic_; }
    size_t topicLen() const { return topicLen_; }
    const char* payload() const { return payload_; }
    size_t payloadLen() const { return payloadLen_; }
    size_t total() const { return total_; }
    const char* reason() const { return reason_; }
    // Bytes held for a message still arriving in chunks.
    size_t held() const { return buf_ ? topicLen_ + total_ : 0; }

    void release() {
        buf_.reset();
        topic_ = payload_ = nullptr;
        topicLen_ = payloadLen_ = got_ = 0;
    }

   private:
    Result drop(const char* why) {
        reason_ = why;
        dropping_ = true;
        return Result::Dropped;
    }

    // The same as util.h's FreeDeleter/MallocPtr. Not that header: it pulls in ESP-IDF and
    // FreeRTOS, and this one is compiled by the host tests.
    struct Free {
        void operator()(char* p) const { std::free(p); }
    };
    size_t const maxPayload_, maxTopic_;
    std::unique_ptr<char, Free> buf_;
    const char* topic_ = nullptr;
    const char* payload_ = nullptr;
    size_t topicLen_ = 0, payloadLen_ = 0, got_ = 0, total_ = 0;
    const char* reason_ = "";
    bool dropping_ = false;
};
