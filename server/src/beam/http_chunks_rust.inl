    void read_beam_chunks(const std::shared_ptr<Session> &session,
                          const std::shared_ptr<::beam::http::ChunkDecoder> &decoder) {
      auto &source = *session->request->streambuf;
      auto &target = session->request->content_streambuf;
      auto oversized = [&] {
        auto response = std::shared_ptr<Response>(new Response(session, this->config.timeout_content));
        response->write(StatusCode::client_error_payload_too_large);
        response->send_on_delete();
        if(this->on_error)
          this->on_error(session->request, make_error_code::make_error_code(errc::message_size));
      };
      while(source.size() > 0) {
        const auto input = *asio::buffer_sequence_begin(source.data());
        const auto *data = static_cast<const char *>(input.data());
        ::beam::http::ChunkStep step {};
        ::beam::http::beam_http_chunks_step(decoder.get(), data, input.size(),
                                            target.max_size() - target.size(), &step);
        using ::beam::http::ChunkState;
        if(step.state == ChunkState::invalid) {
          if(this->on_error)
            this->on_error(session->request, make_error_code::make_error_code(errc::protocol_error));
          return;
        }
        if(step.state == ChunkState::too_large) {
          oversized();
          return;
        }
        if(step.state == ChunkState::data) {
          target.commit(asio::buffer_copy(target.prepare(step.data_len),
                                           asio::buffer(data + step.data_offset, step.data_len)));
        }
        source.consume(step.consumed);
        if(step.state == ChunkState::done) {
          this->find_resource(session);
          return;
        }
        if(step.state == ChunkState::more)
          break;
      }
      const auto capacity = std::min<std::size_t>(8192, source.max_size() - source.size());
      if(capacity == 0) {
        oversized();
        return;
      }
      session->connection->socket->async_read_some(source.prepare(capacity),
        [this, session, decoder](const error_code &ec, std::size_t received) {
          auto lock = session->connection->handler_runner->continue_lock();
          if(!lock)
            return;
          if(ec) {
            if(this->on_error)
              this->on_error(session->request, ec);
          }
          else {
            session->request->streambuf->commit(received);
            read_beam_chunks(session, decoder);
          }
        });
    }

