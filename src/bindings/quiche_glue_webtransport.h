#pragma once

#include <cstdint>
#include <optional>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "quiche/quic/core/crypto/quic_crypto_client_config.h"
#include "quiche/quic/core/http/http_constants.h"
#include "quiche/quic/core/http/http_frames.h"
#include "quiche/quic/core/http/quic_connection_migration_manager.h"
#include "quiche/quic/core/http/quic_spdy_client_session.h"
#include "quiche/quic/core/http/quic_spdy_session.h"
#include "quiche/quic/core/quic_config.h"
#include "quiche/quic/core/quic_connection.h"
#include "quiche/quic/core/quic_server_id.h"
#include "quiche/quic/core/quic_versions.h"

namespace quiche_py {

inline quic::QuicConfig MakeWebTransportConfig() {
  quic::QuicConfig config;
  // draft-ietf-webtrans-http3-17 Section 3.1 は reset_stream_at の広告を要求する。
  config.SetReliableStreamReset(true);
  return config;
}

// WebTransportClient と MoqtClient は WebTransport の版交渉を共有する。
class WebTransportClientSession final : public quic::QuicSpdyClientSession {
 public:
  WebTransportClientSession(
      const quic::QuicConfig& config,
      const quic::ParsedQuicVersionVector& supported_versions,
      quic::QuicConnection* connection,
      const quic::QuicServerId& server_id,
      quic::QuicCryptoClientConfig* crypto_config)
      : quic::QuicSpdyClientSession(
            config,
            supported_versions,
            connection,
            /*visitor=*/nullptr,
            /*writer=*/nullptr,
            /*migration_helper=*/nullptr,
            quic::QuicConnectionMigrationConfig{
                .allow_server_preferred_address = false},
            server_id,
            crypto_config,
            quic::QuicPriorityType::kWebTransport) {}

  // ピアの SETTINGS を受信してから、CONNECT の :protocol を決める。
  absl::StatusOr<absl::string_view> ConnectProtocol() {
    const std::optional<quic::WebTransportHttp3Version> version =
        SupportedWebTransportVersion();
    if (!version.has_value()) {
      return absl::FailedPreconditionError(
          "QUIC server does not support WebTransport");
    }
    if (*version < quic::WebTransportHttp3Version::kDraft17) {
      return "webtransport";
    }

    // draft-ietf-webtrans-http3-17 Section 3.1: 必須の SETTINGS と QUIC
    // トランスポートパラメーターが揃うまで CONNECT を送らない。
    if (!peer_enabled_extended_connect_) {
      return absl::FailedPreconditionError(
          "WebTransport draft-17 requires SETTINGS_ENABLE_CONNECT_PROTOCOL=1 "
          "from the peer");
    }
    if (local_max_datagram_frame_size_ == 0 ||
        peer_max_datagram_frame_size_ == 0) {
      return absl::FailedPreconditionError(
          "WebTransport draft-17 requires max_datagram_frame_size > 0 at both "
          "endpoints");
    }
    if (!connection()->reliable_stream_reset_enabled()) {
      return absl::FailedPreconditionError(
          "WebTransport draft-17 requires RESET_STREAM_AT at both endpoints");
    }
    // draft-ietf-webtrans-http3-17 Section 3.2 の CONNECT トークン。
    return "webtransport-h3";
  }

 private:
  quic::WebTransportHttp3VersionSet LocallySupportedWebTransportVersions()
      const override {
    return quic::WebTransportHttp3VersionSet(
        {quic::WebTransportHttp3Version::kDraft02,
         quic::WebTransportHttp3Version::kDraft07,
         quic::WebTransportHttp3Version::kDraft17});
  }

  quic::HttpDatagramSupport LocalHttpDatagramSupport() override {
    return quic::HttpDatagramSupport::kRfcAndDraft04;
  }

  bool OnSettingsFrame(const quic::SettingsFrame& frame,
                       absl::Span<const uint64_t> wire_order) override {
    // 上流は draft-02 の広告だけでも allow_extended_connect() を有効にする。
    // draft-17 では RFC 9220 の設定を実際に受信したことを検査する。
    const auto setting =
        frame.values.find(quic::SETTINGS_ENABLE_CONNECT_PROTOCOL);
    peer_enabled_extended_connect_ =
        setting != frame.values.end() && setting->second == 1;
    return quic::QuicSpdyClientSession::OnSettingsFrame(frame, wire_order);
  }

  void OnConfigNegotiated() override {
    // QuicSession::config() はハンドシェイク完了後に破棄され、SETTINGS を
    // 受信して CONNECT を送る時点では参照できない。draft-17 の判定に必要な
    // トランスポートパラメーターは交渉時点で控えておく。
    const quic::QuicConfig& quic_config = *config();
    local_max_datagram_frame_size_ =
        quic_config.GetMaxDatagramFrameSizeToSend();
    peer_max_datagram_frame_size_ =
        quic_config.HasReceivedMaxDatagramFrameSize()
            ? quic_config.ReceivedMaxDatagramFrameSize()
            : 0;
    quic::QuicSpdyClientSession::OnConfigNegotiated();
  }

  uint64_t local_max_datagram_frame_size_ = 0;
  uint64_t peer_max_datagram_frame_size_ = 0;
  bool peer_enabled_extended_connect_ = false;
};

}  // namespace quiche_py
