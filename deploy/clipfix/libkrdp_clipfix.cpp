#include <dlfcn.h>

#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <QByteArray>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QMimeData>
#include <QObject>
#include <QString>
#include <QUrl>
#include <cstdio>

#include <freerdp/channels/cliprdr.h>
#include <freerdp/server/cliprdr.h>
#include <freerdp/utils/cliprdr_utils.h>

#include <winpr/shell.h>

#include <KSystemClipboard>

#include "/home/erast/Development/_rdpfix/krdp/src/Clipboard.h"
#include "/home/erast/Development/_rdpfix/krdp/src/PeerContext_p.h"
#include "/home/erast/Development/_rdpfix/krdp/src/RdpConnection.h"

namespace KRdp
{
class AbstractSession : public QObject
{
public:
    void clipboardDataChanged(const QMimeData *data);
};

class PlasmaScreencastV1Session : public AbstractSession
{
public:
    void start();
    void setClipboardData(std::unique_ptr<QMimeData> data);
};
} // namespace KRdp

namespace
{
using namespace KRdp;

constexpr UINT32 kFmtFileGroupDescriptor = 0xC001;
constexpr UINT32 kFmtFileContents = 0xC002;
constexpr quint32 kFileChunkSize = 1024 * 1024; // 1 MiB chunks

struct ClipboardPrivateMirror {
    using ClipContextPtr = std::unique_ptr<CliprdrServerContext, decltype(&cliprdr_server_context_free)>;

    Clipboard *q;
    RdpConnection *session;
    ClipContextPtr clipContext = ClipContextPtr(nullptr, cliprdr_server_context_free);
    bool enabled = false;
    const QMimeData *serverData = nullptr;
    std::unique_ptr<QMimeData> clientData;
};

class ClipboardLayout : public QObject
{
public:
    const std::unique_ptr<ClipboardPrivateMirror> d;
};

struct OutgoingFileState {
    std::vector<QString> files;
};

struct IncomingFileEntry {
    QString name;
    QString localPath;
    quint64 size = 0;
    quint64 offset = 0;
    bool complete = false;
};

struct PendingRequest {
    size_t fileIndex = 0;
    quint64 offset = 0;
    quint32 requested = 0;
};

struct IncomingFileState {
    UINT32 descriptorFormatId = 0;
    UINT32 contentsFormatId = 0;
    UINT32 pendingFormatRequestId = 0;
    std::vector<IncomingFileEntry> files;
    std::unordered_map<UINT32, PendingRequest> pending;
    QString baseDir;
    UINT32 nextStreamId = 1;
    bool published = false;
};

std::mutex gStateMutex;
std::unordered_map<const Clipboard *, OutgoingFileState> gOutgoing;
std::unordered_map<const Clipboard *, IncomingFileState> gIncoming;

static ClipboardPrivateMirror *priv(Clipboard *clipboard)
{
    return reinterpret_cast<ClipboardLayout *>(clipboard)->d.get();
}

static OutgoingFileState getOutgoing(const Clipboard *clipboard)
{
    std::scoped_lock lock(gStateMutex);
    auto it = gOutgoing.find(clipboard);
    if (it == gOutgoing.end()) {
        return {};
    }
    return it->second;
}

static void setOutgoing(const Clipboard *clipboard, OutgoingFileState state)
{
    std::scoped_lock lock(gStateMutex);
    gOutgoing[clipboard] = std::move(state);
}

static IncomingFileState getIncoming(const Clipboard *clipboard)
{
    std::scoped_lock lock(gStateMutex);
    auto it = gIncoming.find(clipboard);
    if (it == gIncoming.end()) {
        return {};
    }
    return it->second;
}

static void setIncoming(const Clipboard *clipboard, IncomingFileState state)
{
    std::scoped_lock lock(gStateMutex);
    gIncoming[clipboard] = std::move(state);
}

static void clearIncoming(const Clipboard *clipboard)
{
    std::scoped_lock lock(gStateMutex);
    gIncoming.erase(clipboard);
}

using StartFn = void (*)(PlasmaScreencastV1Session *);
static StartFn resolveOriginalStart()
{
    static auto fn = reinterpret_cast<StartFn>(dlsym(RTLD_NEXT, "_ZN4KRdp25PlasmaScreencastV1Session5startEv"));
    return fn;
}

static std::vector<QString> collectLocalFiles(const QMimeData *data)
{
    std::vector<QString> files;
    if (!data) {
        return files;
    }

    const auto urls = data->urls();
    files.reserve(urls.size());
    for (const auto &url : urls) {
        if (!url.isLocalFile()) {
            continue;
        }
        const auto path = url.toLocalFile();
        QFileInfo fi(path);
        if (!fi.exists() || !fi.isFile()) {
            continue;
        }
        files.push_back(path);
    }
    return files;
}

static UINT queueFileChunkRequest(Clipboard *clipboard, size_t fileIndex)
{
    auto d = priv(clipboard);
    if (!d || !d->clipContext) {
        return CHANNEL_RC_OK;
    }

    auto incoming = getIncoming(clipboard);
    if (fileIndex >= incoming.files.size()) {
        return CHANNEL_RC_OK;
    }

    auto &file = incoming.files[fileIndex];
    if (file.complete) {
        return CHANNEL_RC_OK;
    }

    const quint64 remaining = file.size > file.offset ? (file.size - file.offset) : 0;
    if (remaining == 0) {
        file.complete = true;
        setIncoming(clipboard, std::move(incoming));
        return CHANNEL_RC_OK;
    }

    const quint32 chunk = static_cast<quint32>(std::min<quint64>(remaining, kFileChunkSize));
    const UINT32 streamId = incoming.nextStreamId++;
    CLIPRDR_FILE_CONTENTS_REQUEST req{};
    req.common.msgType = CB_FILECONTENTS_REQUEST;
    req.common.msgFlags = 0;
    req.common.dataLen = 28;
    req.streamId = streamId;
    req.listIndex = static_cast<UINT32>(fileIndex);
    req.dwFlags = FILECONTENTS_RANGE;
    req.nPositionLow = static_cast<UINT32>(file.offset & 0xFFFFFFFFULL);
    req.nPositionHigh = static_cast<UINT32>((file.offset >> 32) & 0xFFFFFFFFULL);
    req.haveClipDataId = FALSE;
    req.clipDataId = 0;

    incoming.pending[streamId] = PendingRequest{fileIndex, file.offset, chunk};
    setIncoming(clipboard, std::move(incoming));

    return d->clipContext->ServerFileContentsRequest(d->clipContext.get(), &req);
}

static void publishIncomingFiles(Clipboard *clipboard)
{
    auto d = priv(clipboard);
    if (!d) {
        return;
    }

    auto incoming = getIncoming(clipboard);
    if (incoming.published || incoming.files.empty() || !incoming.pending.empty()) {
        return;
    }

    for (const auto &f : incoming.files) {
        if (!f.complete) {
            return;
        }
    }

    auto mime = std::make_unique<QMimeData>();
    QList<QUrl> urls;
    urls.reserve(static_cast<int>(incoming.files.size()));
    for (const auto &f : incoming.files) {
        urls.push_back(QUrl::fromLocalFile(f.localPath));
    }
    mime->setUrls(urls);

    d->clientData = std::move(mime);
    incoming.published = true;
    setIncoming(clipboard, std::move(incoming));
    clipboard->clientDataChanged();
}

static UINT handleClientFormatList(Clipboard *clipboard, const CLIPRDR_FORMAT_LIST *formatList)
{
    auto d = priv(clipboard);
    if (!d || !d->clipContext) {
        return CHANNEL_RC_OK;
    }

    IncomingFileState incoming;
    bool hasText = false;

    for (uint32_t i = 0; i < formatList->numFormats; ++i) {
        const auto format = formatList->formats[i];
        if (format.formatId == CF_TEXT || format.formatId == CF_UNICODETEXT || format.formatId == CF_OEMTEXT) {
            hasText = true;
        }

        // File clipboard redirection is intentionally ignored. The previous
        // FILECONTENTS path is not compatible with mstsc and can publish
        // zero-byte files back into the clipboard.
    }

    setIncoming(clipboard, incoming);

    if (hasText) {
        CLIPRDR_FORMAT_DATA_REQUEST req{};
        req.common.msgType = CB_FORMAT_DATA_REQUEST;
        req.common.msgFlags = 0;
        req.common.dataLen = 4;
        req.requestedFormatId = CF_UNICODETEXT;
        incoming.pendingFormatRequestId = req.requestedFormatId;
        setIncoming(clipboard, incoming);
        d->clipContext->ServerFormatDataRequest(d->clipContext.get(), &req);
    }

    CLIPRDR_FORMAT_LIST_RESPONSE response{};
    response.common.msgType = CB_FORMAT_LIST_RESPONSE;
    response.common.msgFlags = CB_RESPONSE_OK;
    d->clipContext->ServerFormatListResponse(d->clipContext.get(), &response);

    return CHANNEL_RC_OK;
}

static UINT handleClientFormatListResponse(Clipboard *, const CLIPRDR_FORMAT_LIST_RESPONSE *)
{
    return CHANNEL_RC_OK;
}

static UINT handleClientFormatDataRequest(Clipboard *clipboard, const CLIPRDR_FORMAT_DATA_REQUEST *request)
{
    auto d = priv(clipboard);
    if (!d || !d->clipContext) {
        return CHANNEL_RC_OK;
    }

    const auto outgoing = getOutgoing(clipboard);
    if (request->requestedFormatId == kFmtFileGroupDescriptor && !outgoing.files.empty()) {
        std::vector<FILEDESCRIPTORW> descriptors(outgoing.files.size());
        for (size_t i = 0; i < outgoing.files.size(); ++i) {
            QFileInfo fi(outgoing.files[i]);
            auto &fd = descriptors[i];
            fd.dwFlags = FD_FILESIZE | FD_ATTRIBUTES | FD_UNICODE;
            fd.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
            const quint64 size = static_cast<quint64>(fi.size());
            fd.nFileSizeHigh = static_cast<DWORD>((size >> 32) & 0xFFFFFFFFULL);
            fd.nFileSizeLow = static_cast<DWORD>(size & 0xFFFFFFFFULL);
            const auto name = fi.fileName();
            const int n = std::min<int>(name.size(), 259);
            for (int j = 0; j < n; ++j) {
                fd.cFileName[j] = static_cast<WCHAR>(name.at(j).unicode());
            }
            fd.cFileName[n] = 0;
        }

        BYTE *serialized = nullptr;
        UINT32 serializedLen = 0;
        const UINT rc = cliprdr_serialize_file_list(descriptors.data(), static_cast<UINT32>(descriptors.size()), &serialized, &serializedLen);
        if (rc != CHANNEL_RC_OK || !serialized || serializedLen == 0) {
            CLIPRDR_FORMAT_DATA_RESPONSE fail{};
            fail.common.msgType = CB_FORMAT_DATA_RESPONSE;
            fail.common.msgFlags = CB_RESPONSE_FAIL;
            d->clipContext->ServerFormatDataResponse(d->clipContext.get(), &fail);
            if (serialized) {
                free(serialized);
            }
            return CHANNEL_RC_OK;
        }

        CLIPRDR_FORMAT_DATA_RESPONSE ok{};
        ok.common.msgType = CB_FORMAT_DATA_RESPONSE;
        ok.common.msgFlags = CB_RESPONSE_OK;
        ok.common.dataLen = serializedLen;
        ok.requestedFormatData = serialized;
        d->clipContext->ServerFormatDataResponse(d->clipContext.get(), &ok);
        free(serialized);
        return CHANNEL_RC_OK;
    }

    if (!d->serverData || request->requestedFormatId != CF_UNICODETEXT) {
        CLIPRDR_FORMAT_DATA_RESPONSE fail{};
        fail.common.msgType = CB_FORMAT_DATA_RESPONSE;
        fail.common.msgFlags = CB_RESPONSE_FAIL;
        d->clipContext->ServerFormatDataResponse(d->clipContext.get(), &fail);
        return CHANNEL_RC_OK;
    }

    const auto text = d->serverData->text();
    QByteArray utf16(reinterpret_cast<const char *>(text.utf16()), (text.length() + 1) * 2);

    CLIPRDR_FORMAT_DATA_RESPONSE ok{};
    ok.common.msgType = CB_FORMAT_DATA_RESPONSE;
    ok.common.msgFlags = CB_RESPONSE_OK;
    ok.common.dataLen = utf16.size();
    ok.requestedFormatData = reinterpret_cast<const BYTE *>(utf16.constData());
    d->clipContext->ServerFormatDataResponse(d->clipContext.get(), &ok);

    return CHANNEL_RC_OK;
}

static UINT handleClientFormatDataResponse(Clipboard *clipboard, const CLIPRDR_FORMAT_DATA_RESPONSE *response)
{
    auto d = priv(clipboard);
    if (!d || !(response->common.msgFlags & CB_RESPONSE_OK)) {
        return CHANNEL_RC_OK;
    }

    auto incoming = getIncoming(clipboard);
    const UINT32 pendingFormatRequestId = incoming.pendingFormatRequestId;
    incoming.pendingFormatRequestId = 0;
    setIncoming(clipboard, incoming);

    if (incoming.descriptorFormatId != 0 && pendingFormatRequestId == incoming.descriptorFormatId) {
        FILEDESCRIPTORW *descriptors = nullptr;
        UINT32 count = 0;
        const UINT rc = cliprdr_parse_file_list(response->requestedFormatData, response->common.dataLen, &descriptors, &count);
        if (rc != CHANNEL_RC_OK || !descriptors || count == 0) {
            if (descriptors) {
                free(descriptors);
            }
            return CHANNEL_RC_OK;
        }

        incoming.files.clear();
        incoming.pending.clear();
        incoming.published = false;
        incoming.nextStreamId = 1;
        incoming.baseDir = QDir::tempPath() + QStringLiteral("/krdp_clip_in_") + QString::number(QDateTime::currentMSecsSinceEpoch());
        QDir().mkpath(incoming.baseDir);

        for (UINT32 i = 0; i < count; ++i) {
            const auto &fd = descriptors[i];
            const QString rawName = QString::fromUtf16(reinterpret_cast<const char16_t *>(fd.cFileName));
            QString safeName = QFileInfo(rawName).fileName();
            if (safeName.isEmpty()) {
                safeName = QStringLiteral("file_%1").arg(i + 1);
            }
            safeName.replace('/', '_');
            safeName.replace('\\', '_');

            IncomingFileEntry entry;
            entry.name = safeName;
            entry.localPath = incoming.baseDir + QStringLiteral("/") + safeName;
            entry.size = (static_cast<quint64>(fd.nFileSizeHigh) << 32) | static_cast<quint64>(fd.nFileSizeLow);
            entry.offset = 0;
            entry.complete = (entry.size == 0);

            QFile out(entry.localPath);
            if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                out.close();
                incoming.files.push_back(entry);
            }
        }
        free(descriptors);

        setIncoming(clipboard, incoming);

        for (size_t i = 0; i < incoming.files.size(); ++i) {
            if (!incoming.files[i].complete) {
                queueFileChunkRequest(clipboard, i);
            }
        }
        publishIncomingFiles(clipboard);
        return CHANNEL_RC_OK;
    }

    const int nCharacters = static_cast<int>(response->common.dataLen / 2) - 1;
    if (nCharacters < 0) {
        setIncoming(clipboard, std::move(incoming));
        d->clientData.reset();
        clipboard->clientDataChanged();
        return CHANNEL_RC_OK;
    }

    d->clientData = std::make_unique<QMimeData>();
    d->clientData->setText(QString::fromUtf16(reinterpret_cast<const char16_t *>(response->requestedFormatData), nCharacters));
    setIncoming(clipboard, std::move(incoming));
    clipboard->clientDataChanged();
    return CHANNEL_RC_OK;
}

static UINT handleClientFileContentsRequest(Clipboard *clipboard, const CLIPRDR_FILE_CONTENTS_REQUEST *request)
{
    auto d = priv(clipboard);
    if (!d || !d->clipContext) {
        return CHANNEL_RC_OK;
    }

    const auto outgoing = getOutgoing(clipboard);
    if (request->listIndex >= outgoing.files.size()) {
        CLIPRDR_FILE_CONTENTS_RESPONSE fail{};
        fail.common.msgType = CB_FILECONTENTS_RESPONSE;
        fail.common.msgFlags = CB_RESPONSE_FAIL;
        fail.streamId = request->streamId;
        d->clipContext->ServerFileContentsResponse(d->clipContext.get(), &fail);
        return CHANNEL_RC_OK;
    }

    const QString &path = outgoing.files[request->listIndex];
    QFileInfo fi(path);

    if (request->dwFlags & FILECONTENTS_SIZE) {
        quint64 size = static_cast<quint64>(fi.size());
        CLIPRDR_FILE_CONTENTS_RESPONSE ok{};
        ok.common.msgType = CB_FILECONTENTS_RESPONSE;
        ok.common.msgFlags = CB_RESPONSE_OK;
        ok.streamId = request->streamId;
        ok.cbRequested = sizeof(size);
        ok.requestedData = reinterpret_cast<const BYTE *>(&size);
        d->clipContext->ServerFileContentsResponse(d->clipContext.get(), &ok);
        return CHANNEL_RC_OK;
    }
    if (request->dwFlags & FILECONTENTS_RANGE) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            CLIPRDR_FILE_CONTENTS_RESPONSE fail{};
            fail.common.msgType = CB_FILECONTENTS_RESPONSE;
            fail.common.msgFlags = CB_RESPONSE_FAIL;
            fail.streamId = request->streamId;
            d->clipContext->ServerFileContentsResponse(d->clipContext.get(), &fail);
            return CHANNEL_RC_OK;
        }

        const quint64 offset = (static_cast<quint64>(request->nPositionHigh) << 32) | request->nPositionLow;
        if (!f.seek(offset)) {
            CLIPRDR_FILE_CONTENTS_RESPONSE fail{};
            fail.common.msgType = CB_FILECONTENTS_RESPONSE;
            fail.common.msgFlags = CB_RESPONSE_FAIL;
            fail.streamId = request->streamId;
            d->clipContext->ServerFileContentsResponse(d->clipContext.get(), &fail);
            return CHANNEL_RC_OK;
        }

        QByteArray data = f.read(request->cbRequested);
        CLIPRDR_FILE_CONTENTS_RESPONSE ok{};
        ok.common.msgType = CB_FILECONTENTS_RESPONSE;
        ok.common.msgFlags = CB_RESPONSE_OK;
        ok.streamId = request->streamId;
        ok.cbRequested = static_cast<UINT32>(data.size());
        ok.requestedData = reinterpret_cast<const BYTE *>(data.constData());
        d->clipContext->ServerFileContentsResponse(d->clipContext.get(), &ok);
        return CHANNEL_RC_OK;
    }

    CLIPRDR_FILE_CONTENTS_RESPONSE fail{};
    fail.common.msgType = CB_FILECONTENTS_RESPONSE;
    fail.common.msgFlags = CB_RESPONSE_FAIL;
    fail.streamId = request->streamId;
    d->clipContext->ServerFileContentsResponse(d->clipContext.get(), &fail);
    return CHANNEL_RC_OK;
}

static UINT handleClientFileContentsResponse(Clipboard *clipboard, const CLIPRDR_FILE_CONTENTS_RESPONSE *response)
{
    if (!(response->common.msgFlags & CB_RESPONSE_OK)) {
        return CHANNEL_RC_OK;
    }

    auto incoming = getIncoming(clipboard);
    auto it = incoming.pending.find(response->streamId);
    if (it == incoming.pending.end()) {
        return CHANNEL_RC_OK;
    }

    const PendingRequest req = it->second;
    incoming.pending.erase(it);

    if (req.fileIndex >= incoming.files.size()) {
        setIncoming(clipboard, std::move(incoming));
        return CHANNEL_RC_OK;
    }

    auto &file = incoming.files[req.fileIndex];
    QFile out(file.localPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Append)) {
        setIncoming(clipboard, std::move(incoming));
        return CHANNEL_RC_OK;
    }

    const QByteArray chunk(reinterpret_cast<const char *>(response->requestedData), static_cast<int>(response->cbRequested));
    out.write(chunk);
    out.close();
    file.offset = req.offset + response->cbRequested;
    if (file.offset >= file.size || response->cbRequested == 0) {
        file.complete = true;
    }

    setIncoming(clipboard, incoming);

    if (!file.complete) {
        queueFileChunkRequest(clipboard, req.fileIndex);
    }

    publishIncomingFiles(clipboard);
    return CHANNEL_RC_OK;
}

template<typename Packet, typename Handler>
static UINT runOnMain(CliprdrServerContext *context, const Packet *packet, Handler handler)
{
    auto *clipboard = reinterpret_cast<Clipboard *>(context->custom);
    UINT state = CHANNEL_RC_OK;
    QMetaObject::invokeMethod(
        clipboard,
        [&]() {
            state = handler(clipboard, packet);
        },
        Qt::BlockingQueuedConnection);
    return state;
}

static UINT clientFormatList(CliprdrServerContext *context, const CLIPRDR_FORMAT_LIST *formatList)
{
    return runOnMain(context, formatList, handleClientFormatList);
}

static UINT clientFormatListResponse(CliprdrServerContext *context, const CLIPRDR_FORMAT_LIST_RESPONSE *formatListResponse)
{
    return runOnMain(context, formatListResponse, handleClientFormatListResponse);
}

static UINT clientFormatDataRequest(CliprdrServerContext *context, const CLIPRDR_FORMAT_DATA_REQUEST *formatDataRequest)
{
    return runOnMain(context, formatDataRequest, handleClientFormatDataRequest);
}

static UINT clientFormatDataResponse(CliprdrServerContext *context, const CLIPRDR_FORMAT_DATA_RESPONSE *formatDataResponse)
{
    return runOnMain(context, formatDataResponse, handleClientFormatDataResponse);
}

static UINT clientFileContentsRequest(CliprdrServerContext *context, const CLIPRDR_FILE_CONTENTS_REQUEST *request)
{
    return runOnMain(context, request, handleClientFileContentsRequest);
}

static UINT clientFileContentsResponse(CliprdrServerContext *context, const CLIPRDR_FILE_CONTENTS_RESPONSE *response)
{
    return runOnMain(context, response, handleClientFileContentsResponse);
}

} // namespace

namespace KRdp
{

bool Clipboard::initialize()
{
    auto d = priv(this);
    if (!d) {
        return false;
    }
    if (d->clipContext) {
        return true;
    }

    auto peerContext = reinterpret_cast<PeerContext *>(d->session->rdpPeer()->context);
    d->clipContext = ClipboardPrivateMirror::ClipContextPtr{cliprdr_server_context_new(peerContext->virtualChannelManager), cliprdr_server_context_free};
    if (!d->clipContext) {
        return false;
    }

    d->clipContext->useLongFormatNames = TRUE;
    d->clipContext->streamFileClipEnabled = FALSE;
    d->clipContext->fileClipNoFilePaths = FALSE;
    d->clipContext->canLockClipData = FALSE;
    d->clipContext->hasHugeFileSupport = FALSE;

    d->clipContext->custom = this;
    d->clipContext->rdpcontext = d->session->rdpPeer()->context;

    d->clipContext->ClientFormatList = ::clientFormatList;
    d->clipContext->ClientFormatListResponse = ::clientFormatListResponse;
    d->clipContext->ClientFormatDataRequest = ::clientFormatDataRequest;
    d->clipContext->ClientFormatDataResponse = ::clientFormatDataResponse;
    d->clipContext->ClientFileContentsRequest = ::clientFileContentsRequest;
    d->clipContext->ClientFileContentsResponse = ::clientFileContentsResponse;

    if (d->clipContext->Start(d->clipContext.get())) {
        return false;
    }

    d->enabled = true;
    return true;
}

void Clipboard::setServerData(const QMimeData *data)
{
    QMetaObject::invokeMethod(
        this,
        [this, data]() {
            auto d = priv(this);
            if (!d) {
                return;
            }

            setOutgoing(this, {});

            if (d->serverData) {
                delete d->serverData;
            }
            d->serverData = data;
            sendServerData();
        },
        Qt::QueuedConnection);
}

void Clipboard::sendServerData()
{
    auto d = priv(this);
    if (!d || !d->enabled || !d->serverData || !d->clipContext) {
        return;
    }

    CLIPRDR_FORMAT formats[3] = {};
    UINT32 n = 0;

    formats[n].formatId = CF_UNICODETEXT;
    formats[n].formatName = nullptr;
    n++;

    CLIPRDR_FORMAT_LIST list{};
    list.common.msgType = CB_FORMAT_LIST;
    list.common.msgFlags = 0;
    list.numFormats = n;
    list.formats = formats;

    d->clipContext->ServerFormatList(d->clipContext.get(), &list);
}

void PlasmaScreencastV1Session::start()
{
    if (auto originalStart = resolveOriginalStart()) {
        originalStart(this);
    }

    auto *self = static_cast<QObject *>(this);
    if (self->property("_krdp_clipfix_connected").toBool()) {
        return;
    }
    self->setProperty("_krdp_clipfix_connected", true);

    QObject::connect(KSystemClipboard::instance(), &KSystemClipboard::changed, self, [this](QClipboard::Mode mode) {
        if (mode != QClipboard::Clipboard) {
            return;
        }

        const auto *data = KSystemClipboard::instance()->mimeData(mode);
        if (!data) {
            return;
        }

        auto *newData = new QMimeData();
        for (const auto &format : data->formats()) {
            newData->setData(format, data->data(format));
        }

        this->clipboardDataChanged(newData);
    });
}

void PlasmaScreencastV1Session::setClipboardData(std::unique_ptr<QMimeData> data)
{
    if (data) {
        KSystemClipboard::instance()->setMimeData(data.release(), QClipboard::Clipboard);
    } else {
        KSystemClipboard::instance()->clear(QClipboard::Clipboard);
    }
}

} // namespace KRdp
