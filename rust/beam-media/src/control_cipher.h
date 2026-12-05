#pragma once

typedef struct BeamControlCipher BeamControlCipher;
BeamControlCipher* beam_client_control_new(const uint8_t key[16], bool controlV2);
void beam_client_control_free(BeamControlCipher*);
