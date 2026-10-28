// Feed synthetic RTP packets through the production FEC queue and depacketizer.
// No sockets, decoder, desktop or thread is created. FEC is advertised as zero;
// unavailable parity reconstruction is a hard test failure, never simulated success.
#include "Limelight-internal.h"
#include <rs.h>
#include <stdio.h>

STREAM_CONFIGURATION StreamConfig;
CONNECTION_LISTENER_CALLBACKS ListenerCallbacks;
DECODER_RENDERER_CALLBACKS VideoCallbacks;
int AppVersionQuad[4] = {7, 1, 450, -1};
int NegotiatedVideoFormat = VIDEO_FORMAT_AV1_MAIN8;

static unsigned completions[32], starts[32], submitted, acknowledged, idrRequests;
static unsigned lastFrame, received, lost;
static bool haveFrame, lastComplete;
static uint16_t sequence;
static uint32_t streamPacket;

static void require(bool ok, const char* reason) {
    if (!ok) { fprintf(stderr, "FAIL: %s\n", reason); exit(1); }
}
static void observation(uint32_t frame, bool complete) {
    require(frame < 32, "synthetic frame range");
    if (complete) {
        ++completions[frame];
        require(haveFrame && frame == lastFrame, "completion must follow this frame's start");
        lastComplete = true;
    }
    else {
        ++starts[frame];
        if (haveFrame && frame == lastFrame) return; // Additional FEC block.
        if (haveFrame) {
            received += lastComplete ? 1 : 0;
            lost += frame - lastFrame - (lastComplete ? 1 : 0);
        }
        lastFrame = frame; haveFrame = true; lastComplete = false;
    }
}
void connectionSawFrame(uint32_t frame) {
    if (ListenerCallbacks.beamVideoFrame) ListenerCallbacks.beamVideoFrame(frame, false);
}
void connectionReceivedCompleteFrame(uint32_t frame, bool ltr) {
    (void)frame; (void)ltr; ++acknowledged; // Existing ACK path, not transport telemetry.
}
void connectionDetectedFrameLoss(uint32_t first, uint32_t last) { (void)first; (void)last; }
void connectionSendFrameFecStatus(PSS_FRAME_FEC_STATUS status) { (void)status; }
void notifyKeyFrameReceived(void) {}
void LiRequestIdrFrame(void) { ++idrRequests; }
bool LiGetCurrentHostDisplayHdrMode(void) { return false; }
bool isReferenceFrameInvalidationEnabled(void) { return false; }
uint64_t PltGetMicroseconds(void) { static uint64_t value = 1; return ++value; }
static int decode(PDECODE_UNIT unit) { (void)unit; ++submitted; return DR_OK; }

// The production depacketizer uses direct submit in this fixture. A queue call
// other than initialization/cleanup would mean the test no longer exercises it.
int LbqInitializeLinkedBlockingQueue(PLINKED_BLOCKING_QUEUE q, int size) {
    memset(q, 0, sizeof(*q)); q->sizeBound = size; return LBQ_SUCCESS;
}
int LbqOfferQueueItem(PLINKED_BLOCKING_QUEUE q, void* d, PLINKED_BLOCKING_QUEUE_ENTRY e) {
    (void)q; (void)d; (void)e; require(false, "unexpected decoder queue"); return LBQ_BOUND_EXCEEDED;
}
int LbqWaitForQueueElement(PLINKED_BLOCKING_QUEUE q, void** d) { (void)q; (void)d; return LBQ_NO_ELEMENT; }
int LbqPollQueueElement(PLINKED_BLOCKING_QUEUE q, void** d) { (void)q; (void)d; return LBQ_NO_ELEMENT; }
int LbqPeekQueueElement(PLINKED_BLOCKING_QUEUE q, void** d) { (void)q; (void)d; return LBQ_NO_ELEMENT; }
PLINKED_BLOCKING_QUEUE_ENTRY LbqFlushQueueItems(PLINKED_BLOCKING_QUEUE q) { (void)q; return NULL; }
PLINKED_BLOCKING_QUEUE_ENTRY LbqDestroyLinkedBlockingQueue(PLINKED_BLOCKING_QUEUE q) { (void)q; return NULL; }
void LbqSignalQueueShutdown(PLINKED_BLOCKING_QUEUE q) { (void)q; }
void LbqSignalQueueUserWake(PLINKED_BLOCKING_QUEUE q) { (void)q; }
int LbqGetItemCount(PLINKED_BLOCKING_QUEUE q) { (void)q; return 0; }
void reed_solomon_init(void) {}
reed_solomon* reed_solomon_new(int d, int p) { (void)d; (void)p; require(false, "unexpected parity reconstruction"); return NULL; }
void reed_solomon_release(reed_solomon* rs) { (void)rs; }
int reed_solomon_decode(reed_solomon* rs, uint8_t** shards, uint8_t* marks, int n, int size) {
    (void)rs; (void)shards; (void)marks; (void)n; (void)size;
    require(false, "zero-FEC fixture cannot reconstruct parity"); return -1;
}

static void packet(PRTP_VIDEO_QUEUE queue, unsigned frame, unsigned block, unsigned lastBlock, bool key) {
    const int offset = sizeof(RTP_PACKET) + 4;
    const bool first = block == 0, last = block == lastBlock;
    const int payload = last ? (first ? 8 : 0) + 4 : StreamConfig.packetSize - sizeof(NV_VIDEO_PACKET);
    const int bytes = offset + sizeof(NV_VIDEO_PACKET) + payload;
    const int reserved = StreamConfig.packetSize + MAX_RTP_HEADER_SIZE;
    char* buffer = calloc(1, reserved + sizeof(RTPV_QUEUE_ENTRY));
    require(buffer != NULL, "packet allocation");
    PRTP_PACKET rtp = (PRTP_PACKET)buffer;
    rtp->header = 0x90; rtp->sequenceNumber = sequence++; rtp->timestamp = frame * 1500;
    PNV_VIDEO_PACKET nv = (PNV_VIDEO_PACKET)(buffer + offset);
    nv->streamPacketIndex = LE32(streamPacket++ << 8); nv->frameIndex = LE32(frame);
    nv->flags = FLAG_CONTAINS_PIC_DATA | (first ? FLAG_SOF : 0) | (last ? FLAG_EOF : 0);
    nv->multiFecFlags = 0x10; nv->multiFecBlocks = (uint8_t)((lastBlock << 6) | (block << 4));
    nv->fecInfo = LE32(1u << 22); // One data packet, zero parity, per FEC block.
    unsigned char* data = (unsigned char*)(nv + 1);
    if (first) {
        data[0] = 1; data[3] = key ? 2 : 1;
        // Last-packet payload includes the frame header for a single-packet frame.
        data[4] = (unsigned char)(last ? payload : 4);
    }
    memset(data + (first ? 8 : 0), 0x12, 4); // AV1 bytes are not decoded by this test.
    PRTPV_QUEUE_ENTRY entry = (PRTPV_QUEUE_ENTRY)(buffer + reserved);
    const int status = RtpvAddPacket(queue, rtp, bytes, entry);
    if (status == RTPF_RET_REJECTED) free(buffer);
    require(status == RTPF_RET_QUEUED, "synthetic packet accepted by real RTP queue");
}

int main(void) {
    RTP_VIDEO_QUEUE queue;
    StreamConfig.packetSize = 128;
    VideoCallbacks.capabilities = CAPABILITY_DIRECT_SUBMIT;
    VideoCallbacks.submitDecodeUnit = decode;
    ListenerCallbacks.beamVideoFrame = observation;
    initializeVideoDepacketizer(StreamConfig.packetSize);
    RtpvInitializeQueue(&queue);

    // Both frames arrive fully but the depacketizer is still waiting for IDR.
    packet(&queue, 1, 0, 0, false); packet(&queue, 2, 0, 0, false);
    require(submitted == 0 && acknowledged == 0, "IDR wait still discards undecodable P frames");
    require(completions[1] == 1 && completions[2] == 1, "IDR wait must not turn received frames into network loss");
    packet(&queue, 3, 0, 0, true);
    require(received == 2 && lost == 0, "transport telemetry records received IDR-wait frames");
    require(submitted == 1 && acknowledged == 1, "IDR still restores ordinary decoding and ACK");

    // A truly missing frame 4 is lost; received P5 is discarded by recovery.
    packet(&queue, 5, 0, 0, false); packet(&queue, 6, 0, 0, false);
    require(lost == 1 && received == 4, "only the actually absent RTP frame is lost");
    require(submitted == 1 && completions[5] == 1, "reference recovery unchanged while received P frame is counted");
    require(idrRequests > 0, "normal recovery still requests IDR");

    // A three-block IDR completes exactly once, only after its final block.
    packet(&queue, 7, 0, 2, true);
    require(completions[7] == 0, "partial multi-block frame is not complete");
    packet(&queue, 7, 1, 2, true);
    require(completions[7] == 0, "second block is not frame completion");
    packet(&queue, 7, 2, 2, true);
    require(completions[7] == 1 && submitted == 2 && acknowledged == 2, "final block yields one completion and ACK");

    // Missing final block8 must never emit completion; later9 marks real loss.
    packet(&queue, 8, 0, 1, false);
    packet(&queue, 9, 0, 0, true);
    require(completions[8] == 0 && completions[9] == 1 && lost == 2, "unrecoverable partial frame remains network loss");

    // The optional callback can be absent without changing reconstruction.
    ListenerCallbacks.beamVideoFrame = NULL;
    packet(&queue, 10, 0, 0, false);
    require(submitted == 4 && acknowledged == 4, "legacy callback-free decoding still works");
    RtpvCleanupQueue(&queue); stopVideoDepacketizer(); destroyVideoDepacketizer();
    puts("PASS: real RTP completion, IDR-wait discard, genuine missing/partial frames, multi-block completion, ACK and legacy callback");
    return 0;
}
