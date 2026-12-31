#include "mqtt_broker.hpp"
#include "engine.hpp"
#include "mongoose.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <iostream>

namespace {
// MQTT 3.1.1 fix fejlec + remaining length dekodolas
// Visszateres: 1 = teljes csomag, 0 = hianyos (varunk meg bajtokra), -1 = hibas
int decode_mqtt_packet(const uint8_t* buf, size_t len, size_t& hdr_len, size_t& rem_len) {
    if (len < 2) return 0;
    size_t mult = 1;
    rem_len = 0;
    size_t pos = 1;
    for (int i = 0; i < 4; ++i) {
        if (pos >= len) return 0;
        uint8_t b = buf[pos++];
        rem_len += static_cast<size_t>(b & 0x7F) * mult;
        if ((b & 0x80) == 0) {
            hdr_len = pos;
            return (len >= hdr_len + rem_len) ? 1 : 0;
        }
        mult *= 128;
    }
    return -1;
}

void send_mqtt_pub(struct mg_connection* c, const std::string& topic, const std::string& payload, bool retain) {
    size_t body_len = 2 + topic.size() + payload.size();
    std::vector<uint8_t> pkt;
    pkt.reserve(5 + body_len);
    pkt.push_back(static_cast<uint8_t>(0x30 | (retain ? 0x01 : 0x00)));
    size_t n = body_len;
    do {
        uint8_t b = static_cast<uint8_t>(n % 128);
        n /= 128;
        if (n > 0) b |= 0x80;
        pkt.push_back(b);
    } while (n > 0);
    pkt.push_back(static_cast<uint8_t>((topic.size() >> 8) & 0xFF));
    pkt.push_back(static_cast<uint8_t>(topic.size() & 0xFF));
    pkt.insert(pkt.end(), topic.begin(), topic.end());
    pkt.insert(pkt.end(), payload.begin(), payload.end());
    mg_send(c, pkt.data(), pkt.size());
}

void send_mqtt_simple(struct mg_connection* c, uint8_t type_byte, const uint8_t* payload, size_t len) {
    std::vector<uint8_t> pkt;
    pkt.reserve(5 + len);
    pkt.push_back(type_byte);
    size_t n = len;
    do {
        uint8_t b = static_cast<uint8_t>(n % 128);
        n /= 128;
        if (n > 0) b |= 0x80;
        pkt.push_back(b);
    } while (n > 0);
    if (payload && len > 0) pkt.insert(pkt.end(), payload, payload + len);
    mg_send(c, pkt.data(), pkt.size());
}
} // namespace

bool MqttBroker::topic_matches(const std::string& filter, const std::string& topic) {
    size_t fi = 0, ti = 0;
    while (fi < filter.size() && ti < topic.size()) {
        if (filter[fi] == '#') return true;
        if (filter[fi] == '+') {
            while (ti < topic.size() && topic[ti] != '/') ti++;
            fi++;
        } else {
            if (filter[fi] != topic[ti]) return false;
            fi++;
            ti++;
        }
    }
    if (fi < filter.size() && filter[fi] == '#') return true;
    if (fi + 1 < filter.size() && filter[fi] == '/' && filter[fi + 1] == '#') return true;
    return fi == filter.size() && ti == topic.size();
}

void MqttBroker::push_log(const std::string& dir, const std::string& topic, const std::string& payload) {
    std::time_t now = std::time(nullptr);
    char ts[16];
    std::strftime(ts, sizeof(ts), "%H:%M:%S", std::localtime(&now));
    m_logs.push_front({ts, dir, topic, payload});
    if (m_logs.size() > 25) m_logs.pop_back();
}

std::string MqttBroker::log_json() const {
    std::string json = "[";
    for (size_t i = 0; i < m_logs.size(); ++i) {
        if (i > 0) json += ",";
        const auto& e = m_logs[i];
        json += "{\"time\":\"" + Engine::json_escape(e.time) + "\""
                ",\"dir\":\"" + Engine::json_escape(e.dir) + "\""
                ",\"topic\":\"" + Engine::json_escape(e.topic) + "\""
                ",\"payload\":\"" + Engine::json_escape(e.payload) + "\"}";
    }
    return json + "]";
}

bool MqttBroker::check_connect_auth(const uint8_t* buf, size_t len) const {
    if (m_user.empty()) return true;
    if (!buf || len < 10) return false;

    size_t pos = 0;
    auto read_str = [&](std::string& out) -> bool {
        if (pos + 2 > len) return false;
        uint16_t slen = (static_cast<uint16_t>(buf[pos]) << 8) | buf[pos + 1];
        pos += 2;
        if (pos + slen > len) return false;
        out.assign(reinterpret_cast<const char*>(buf + pos), slen);
        pos += slen;
        return true;
    };

    std::string proto;
    if (!read_str(proto)) return false;
    if (pos + 4 > len) return false;
    pos += 1; // protocol level
    uint8_t flags = buf[pos++];
    pos += 2; // keepalive

    bool has_will = (flags & 0x04) != 0;
    bool has_pass = (flags & 0x40) != 0;
    bool has_user = (flags & 0x80) != 0;

    std::string client_id, skip, user, pass;
    if (!read_str(client_id)) return false;
    if (has_will) {
        if (!read_str(skip) || !read_str(skip)) return false;
    }
    if (!has_user || !read_str(user)) return false;
    if (has_pass && !read_str(pass)) return false;

    return (user == m_user && pass == m_pass);
}

bool MqttBroker::start(struct mg_mgr* mgr, int port, const std::string& user, const std::string& pass) {
    stop();
    m_port = port;
    m_user = user;
    m_pass = pass;
    // Kozvetlen TCP figyeles: 100%-os kontroll az MQTT 3.1.1 csomagok felett
    std::string addr = "tcp://0.0.0.0:" + std::to_string(port);
    m_listener = mg_listen(mgr, addr.c_str(), ev_handler, this);
    if (m_listener) {
        std::cout << "[MQTT BROKER] Elindult a " << port << "-as porton (auth: "
                  << (m_user.empty() ? "ki" : "be") << ")" << std::endl;
        return true;
    }
    std::cerr << "[MQTT BROKER] Nem sikerult elinditani a " << port << "-as porton!" << std::endl;
    return false;
}

void MqttBroker::stop() {
    for (auto* c : m_clients) {
        if (c) c->is_closing = 1;
    }
    m_clients.clear();
    m_subs.clear();
    if (m_listener) {
        m_listener->is_closing = 1;
        m_listener = nullptr;
        std::cout << "[MQTT BROKER] Leallitva" << std::endl;
    }
}

void MqttBroker::publish(const std::string& topic, const std::string& payload, bool retain) {
    if (retain) {
        if (payload.empty()) m_retained.erase(topic);
        else m_retained[topic] = payload;
    }
    std::cout << "[MQTT OUT] " << topic << " = " << payload << std::endl;
    push_log("OUT", topic, payload);
    for (const auto& sub : m_subs) {
        if (sub.conn && topic_matches(sub.filter, topic)) {
            send_mqtt_pub(sub.conn, topic, payload, retain);
        }
    }
}

void MqttBroker::remove_client(struct mg_connection* c) {
    m_clients.erase(std::remove(m_clients.begin(), m_clients.end(), c), m_clients.end());
    m_subs.erase(std::remove_if(m_subs.begin(), m_subs.end(),
                                [c](const Sub& s) { return s.conn == c; }),
                 m_subs.end());
}

void MqttBroker::ev_handler(struct mg_connection* c, int ev, void* ev_data) {
    auto* self = static_cast<MqttBroker*>(c->fn_data);
    if (self) self->handle_event(c, ev, ev_data);
}

void MqttBroker::handle_event(struct mg_connection* c, int ev, void* /*ev_data*/) {
    if (ev == MG_EV_READ) {
        while (c->recv.len >= 2) {
            const auto* buf = reinterpret_cast<const uint8_t*>(c->recv.buf);
            size_t hdr_len = 0, rem_len = 0;
            int status = decode_mqtt_packet(buf, c->recv.len, hdr_len, rem_len);
            if (status == 0) break; // Hianyos csomag, varunk meg adatra
            if (status < 0) {
                c->is_closing = 1;
                break;
            }

            uint8_t first = buf[0];
            uint8_t cmd = first >> 4;
            const uint8_t* body = buf + hdr_len;
            size_t pkt_len = hdr_len + rem_len;

            if (cmd == 1) { // CONNECT
                if (!check_connect_auth(body, rem_len)) {
                    uint8_t resp[2] = {0, 5};
                    send_mqtt_simple(c, 0x20, resp, 2);
                    c->is_draining = 1;
                    std::cout << "[MQTT BROKER] Hibas hitelesites, kapcsolat elutasitva" << std::endl;
                    mg_iobuf_del(&c->recv, 0, pkt_len);
                    return;
                }
                if (std::find(m_clients.begin(), m_clients.end(), c) == m_clients.end()) {
                    m_clients.push_back(c);
                }
                uint8_t resp[2] = {0, 0};
                send_mqtt_simple(c, 0x20, resp, 2);
                std::cout << "[MQTT BROKER] Uj kliens csatlakozott (osszesen: " << m_clients.size() << ")" << std::endl;
            } else if (cmd == 3) { // PUBLISH
                bool retain = (first & 0x01) != 0;
                uint8_t qos = (first >> 1) & 0x03;
                if (rem_len >= 2) {
                    size_t pos = 0;
                    uint16_t tlen = (static_cast<uint16_t>(body[pos]) << 8) | body[pos + 1];
                    pos += 2;
                    if (pos + tlen <= rem_len) {
                        std::string topic(reinterpret_cast<const char*>(body + pos), tlen);
                        pos += tlen;
                        uint16_t pkt_id = 0;
                        if (qos > 0 && pos + 2 <= rem_len) {
                            pkt_id = (static_cast<uint16_t>(body[pos]) << 8) | body[pos + 1];
                            pos += 2;
                        }
                        std::string payload(reinterpret_cast<const char*>(body + pos), rem_len - pos);

                        if (retain) {
                            if (payload.empty()) m_retained.erase(topic);
                            else m_retained[topic] = payload;
                        }
                        std::cout << "[MQTT IN] " << topic << " = " << payload << std::endl;
                        push_log("IN", topic, payload);

                        for (const auto& sub : m_subs) {
                            if (sub.conn && topic_matches(sub.filter, topic)) {
                                send_mqtt_pub(sub.conn, topic, payload, false);
                            }
                        }
                        if (qos == 1) {
                            uint8_t ack[2] = {
                                static_cast<uint8_t>(pkt_id >> 8),
                                static_cast<uint8_t>(pkt_id & 0xFF)
                            };
                            send_mqtt_simple(c, 0x40, ack, 2);
                        }
                        if (m_on_message) m_on_message(topic, payload);
                    }
                }
            } else if (cmd == 8) { // SUBSCRIBE
                if (rem_len >= 2) {
                    size_t pos = 0;
                    uint16_t pkt_id = (static_cast<uint16_t>(body[pos]) << 8) | body[pos + 1];
                    pos += 2;
                    std::vector<uint8_t> suback = {
                        static_cast<uint8_t>(pkt_id >> 8),
                        static_cast<uint8_t>(pkt_id & 0xFF)
                    };
                    std::vector<std::string> new_filters;
                    while (pos + 2 <= rem_len) {
                        uint16_t tlen = (static_cast<uint16_t>(body[pos]) << 8) | body[pos + 1];
                        pos += 2;
                        if (pos + tlen + 1 > rem_len) break;
                        std::string f(reinterpret_cast<const char*>(body + pos), tlen);
                        pos += tlen;
                        uint8_t qos = body[pos++];
                        m_subs.push_back({c, f});
                        new_filters.push_back(f);
                        suback.push_back(qos > 1 ? 1 : qos);
                        std::cout << "[MQTT BROKER] Feliratkozas: " << f << std::endl;
                    }
                    send_mqtt_simple(c, 0x90, suback.data(), suback.size());

                    for (const auto& f : new_filters) {
                        for (const auto& [rt, rp] : m_retained) {
                            if (topic_matches(f, rt)) {
                                send_mqtt_pub(c, rt, rp, true);
                            }
                        }
                    }
                }
            } else if (cmd == 10) { // UNSUBSCRIBE
                if (rem_len >= 2) {
                    size_t pos = 0;
                    uint16_t pkt_id = (static_cast<uint16_t>(body[pos]) << 8) | body[pos + 1];
                    pos += 2;
                    while (pos + 2 <= rem_len) {
                        uint16_t tlen = (static_cast<uint16_t>(body[pos]) << 8) | body[pos + 1];
                        pos += 2;
                        if (pos + tlen > rem_len) break;
                        std::string f(reinterpret_cast<const char*>(body + pos), tlen);
                        pos += tlen;
                        m_subs.erase(std::remove_if(m_subs.begin(), m_subs.end(),
                                                    [&](const Sub& s) { return s.conn == c && s.filter == f; }),
                                     m_subs.end());
                    }
                    uint8_t ack[2] = {
                        static_cast<uint8_t>(pkt_id >> 8),
                        static_cast<uint8_t>(pkt_id & 0xFF)
                    };
                    send_mqtt_simple(c, 0xB0, ack, 2);
                }
            } else if (cmd == 12) { // PINGREQ
                send_mqtt_simple(c, 0xD0, nullptr, 0);
            } else if (cmd == 14) { // DISCONNECT
                c->is_closing = 1;
            } else {
                // Nem MQTT forgalom (pl. bongeszo) -> kapcsolat bontasa
                c->is_closing = 1;
                mg_iobuf_del(&c->recv, 0, c->recv.len);
                return;
            }

            mg_iobuf_del(&c->recv, 0, pkt_len);
        }
    } else if (ev == MG_EV_CLOSE) {
        if (c == m_listener) {
            m_listener = nullptr;
        } else {
            remove_client(c);
        }
    }
}
