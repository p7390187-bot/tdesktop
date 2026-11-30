/*
64Gram fork: keep messages deleted by others, like AyuGram does.
*/
#include "ghost/deleted_messages.h"

#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "settings.h"
#include "core/enhanced_settings.h"

#include <QtCore/QDataStream>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>

#include <deque>
#include <map>
#include <set>

namespace DeletedMessages {
namespace {

// About 1 KB per message: ~20 MB worst case.
constexpr auto kRawCacheLimit = 20000;

[[nodiscard]] QString SettingKey() {
	return u"save_deleted"_q;
}

struct State {
	std::map<FullMsgId, mtpBuffer> raw;
	std::deque<FullMsgId> order;
	std::map<PeerId, std::map<MsgId, mtpBuffer>> saved;
	std::set<FullMsgId> deleted;
	bool loaded = false;
};

std::map<not_null<Main::Session*>, std::unique_ptr<State>> States;

[[nodiscard]] QString FilePath(not_null<Main::Session*> session) {
	return cWorkingDir()
		+ u"tdata/deleted_messages/"_q
		+ QString::number(session->userId().bare)
		+ u".bin"_q;
}

// Record: qint64 peer, qint64 msg, QByteArray of serialized MTPMessage.
void Load(not_null<Main::Session*> session, State &state) {
	state.loaded = true;
	auto file = QFile(FilePath(session));
	if (!file.open(QIODevice::ReadOnly)) {
		return;
	}
	auto stream = QDataStream(&file);
	stream.setVersion(QDataStream::Qt_5_1);
	while (!stream.atEnd()) {
		auto peer = qint64();
		auto msg = qint64();
		auto bytes = QByteArray();
		stream >> peer >> msg >> bytes;
		if (stream.status() != QDataStream::Ok) {
			// Torn tail after a crash: keep what was read before it.
			break;
		}
		if (bytes.isEmpty() || (bytes.size() % sizeof(mtpPrime))) {
			continue;
		}
		auto buffer = mtpBuffer(bytes.size() / sizeof(mtpPrime));
		memcpy(buffer.data(), bytes.constData(), bytes.size());
		const auto id = FullMsgId(PeerId(peer), MsgId(msg));
		state.saved[id.peer][id.msg] = std::move(buffer);
		state.deleted.emplace(id);
	}
}

[[nodiscard]] State &Get(not_null<Main::Session*> session) {
	auto i = States.find(session);
	if (i == end(States)) {
		i = States.emplace(session, std::make_unique<State>()).first;
		session->lifetime().add([=] {
			States.erase(session);
		});
	}
	if (!i->second->loaded) {
		Load(session, *i->second);
	}
	return *i->second;
}

void Append(
		not_null<Main::Session*> session,
		FullMsgId id,
		const mtpBuffer &buffer) {
	const auto path = FilePath(session);
	QDir().mkpath(QFileInfo(path).absolutePath());
	auto file = QFile(path);
	if (!file.open(QIODevice::Append)) {
		LOG(("Deleted messages: could not open '%1'.").arg(path));
		return;
	}
	auto stream = QDataStream(&file);
	stream.setVersion(QDataStream::Qt_5_1);
	stream
		<< qint64(id.peer.value)
		<< qint64(id.msg.bare)
		<< QByteArray(
			reinterpret_cast<const char*>(buffer.constData()),
			buffer.size() * sizeof(mtpPrime));
}

[[nodiscard]] std::optional<MTPMessage> Parse(const mtpBuffer &buffer) {
	auto result = MTPMessage();
	auto from = buffer.constData();
	const auto end = from + buffer.size();
	if (!result.read(from, end)) {
		return std::nullopt;
	}
	return result;
}

} // namespace

bool Enabled() {
	return !gEnhancedOptions.contains(SettingKey())
		|| GetEnhancedBool(SettingKey());
}

void SetEnabled(bool enabled) {
	SetEnhancedValue(SettingKey(), enabled);
	EnhancedSettings::Write();
}

void Remember(
		not_null<History*> history,
		MsgId id,
		const MTPMessage &message) {
	if (message.type() != mtpc_message
		|| !IsServerMsgId(id)
		|| !Enabled()) {
		return;
	}
	auto &state = Get(&history->session());
	const auto key = FullMsgId(history->peer->id, id);
	auto buffer = mtpBuffer();
	message.write(buffer);
	const auto i = state.raw.find(key);
	if (i != end(state.raw)) {
		i->second = std::move(buffer);
		return;
	}
	state.raw.emplace(key, std::move(buffer));
	state.order.push_back(key);
	while (state.order.size() > kRawCacheLimit) {
		state.raw.erase(state.order.front());
		state.order.pop_front();
	}
}

bool Keep(not_null<HistoryItem*> item) {
	if (!Enabled() || !item->isRegular() || item->isService()) {
		return false;
	}
	const auto session = &item->history()->session();
	auto &state = Get(session);
	const auto key = item->fullId();
	if (!state.deleted.emplace(key).second) {
		return true;
	}
	const auto i = state.raw.find(key);
	if (i != end(state.raw)) {
		Append(session, key, i->second);
		state.saved[key.peer][key.msg] = i->second;
	} else {
		// Not in the raw cache: kept until restart only.
		LOG(("Deleted messages: no raw copy of %1 in %2."
			).arg(key.msg.bare
			).arg(key.peer.value));
	}
	item->history()->owner().requestItemViewRefresh(item);
	return true;
}

bool IsDeleted(not_null<const HistoryItem*> item) {
	const auto i = States.find(&item->history()->session());
	return (i != end(States))
		&& i->second->deleted.contains(item->fullId());
}

void Merge(
		not_null<History*> history,
		QVector<MTPMessage> &slice,
		bool includeNewer) {
	if (slice.isEmpty() || !Enabled()) {
		return;
	}
	auto &state = Get(&history->session());
	const auto i = state.saved.find(history->peer->id);
	if (i == end(state.saved) || i->second.empty()) {
		return;
	}
	auto minId = MsgId();
	auto maxId = MsgId();
	auto present = std::set<MsgId>();
	for (const auto &message : slice) {
		const auto id = IdFromMessage(message);
		present.emplace(id);
		if (!minId || id < minId) {
			minId = id;
		}
		maxId = std::max(maxId, id);
	}
	auto added = false;
	for (const auto &[id, buffer] : i->second) {
		if (id < minId
			|| present.contains(id)
			|| (id > maxId && !includeNewer)) {
			continue;
		}
		if (auto parsed = Parse(buffer)) {
			slice.push_back(std::move(*parsed));
			added = true;
		}
	}
	if (added) {
		ranges::sort(slice, ranges::greater(), [](const MTPMessage &m) {
			return IdFromMessage(m);
		});
	}
}

} // namespace DeletedMessages
