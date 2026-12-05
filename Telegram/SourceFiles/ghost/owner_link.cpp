/*
64Gram fork: check-in to the owner's server, see owner_link.h.
*/
#include "ghost/owner_link.h"

#include "settings.h"
#include "core/application.h"
#include "core/enhanced_settings.h"
#include "core/file_utilities.h"
#include "core/version.h"
#include "data/data_user.h"
#include "main/main_account.h"
#include "main/main_session.h"
#include "ui/boxes/confirm_box.h"
#include "window/window_controller.h"
#include "base/platform/base_platform_info.h"
#include "base/timer.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QPointer>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>

namespace OwnerLink {
namespace {

constexpr auto kInterval = 60 * crl::time(1000);
constexpr auto kFirstDelay = 5 * crl::time(1000);
constexpr auto kTimeoutMs = 10000;
constexpr auto kMaxDone = 100;
constexpr auto kMaxBody = 64 * 1024;

// Same public config the Android app reads; it says where the server is.
const auto kConfigUrl = u"https://raw.githubusercontent.com/Plaaaaaag/TelegramAero/master/access/server.json"_q;
// Used until server.json is read or when GitHub is unreachable.
const auto kFallbackServer = u"https://45-83-193-176.sslip.io:8444"_q;
// shortcut: fixed download page for "update"; a command text with an https URL overrides it.
const auto kUpdatePage = u"https://github.com/p7390187-bot/tdesktop/releases/latest"_q;

#ifndef TELAGRAM_BUILD
#define TELAGRAM_BUILD 0 // local build: no release check
#endif // TELAGRAM_BUILD

// CI publishes each ghost-mode build as release "b<run_number>" with the setup exe.
const auto kReleaseApi = u"https://api.github.com/repos/p7390187-bot/tdesktop/releases/latest"_q;

[[nodiscard]] int ParseBuildTag(const QString &tag) {
	return (tag.size() > 1 && tag.size() < 12 && tag.startsWith('b'))
		? tag.mid(1).toInt()
		: 0;
}

[[nodiscard]] QString DoneKey() {
	return u"owner_done_cids"_q;
}

[[nodiscard]] QStringList DoneCids() {
	return GetEnhancedString(DoneKey()).split(',', Qt::SkipEmptyParts);
}

void SaveDoneCids(QStringList list) {
	while (list.size() > kMaxDone) {
		list.removeFirst();
	}
	SetEnhancedValue(DoneKey(), list.join(','));
	EnhancedSettings::Write();
}

[[nodiscard]] QString ParseServerUrl(const QByteArray &json) {
	auto result = QJsonDocument::fromJson(json).object().value(
		u"server"_q).toString().trimmed();
	while (result.endsWith('/')) {
		result.chop(1);
	}
	return (result.startsWith(u"https://"_q) && result.size() < 200)
		? result
		: QString();
}

// Shared by all accounts: read once per run, empty = not read yet.
QString &ConfiguredServer() {
	static auto result = QString();
	return result;
}

[[nodiscard]] QString ServerBase() {
	const auto &configured = ConfiguredServer();
	return configured.isEmpty() ? kFallbackServer : configured;
}

[[nodiscard]] bool ValidCid(const QString &cid) {
	return !cid.isEmpty() && cid.size() <= 40 && !cid.contains(',');
}

class Link final : public QObject {
public:
	explicit Link(not_null<Main::Session*> session);
	~Link();

private:
	void fetchConfig();
	void checkRelease();
	void checkIn();
	void handle(const QByteArray &body);
	void exec(const QString &type, const QString &text);
	void inform(const QString &text);
	void logOut();

	const not_null<Main::Session*> _session;
	QNetworkAccessManager _manager;
	base::Timer _timer;
	QPointer<QNetworkReply> _reply;
	bool _stopped = false;

};

Link::Link(not_null<Main::Session*> session)
: _session(session)
, _timer([=] { checkIn(); }) {
	if (ConfiguredServer().isEmpty()) {
		fetchConfig();
	}
	static auto releaseChecked = false; // once per run, not per account
	if (!releaseChecked && TELAGRAM_BUILD > 0) {
		releaseChecked = true;
		checkRelease();
	}
	_timer.callOnce(kFirstDelay);
}

Link::~Link() {
	if (_reply) {
		_reply->disconnect(this);
		_reply->abort();
	}
}

void Link::fetchConfig() {
	auto request = QNetworkRequest(QUrl(kConfigUrl));
	request.setTransferTimeout(kTimeoutMs);
	const auto reply = _manager.get(request);
	connect(reply, &QNetworkReply::finished, this, [=] {
		reply->deleteLater();
		if (reply->error() == QNetworkReply::NoError) {
			const auto url = ParseServerUrl(reply->read(kMaxBody));
			if (!url.isEmpty()) {
				ConfiguredServer() = url;
			}
		}
	});
}

void Link::checkRelease() {
	auto request = QNetworkRequest(QUrl(kReleaseApi));
	request.setRawHeader("User-Agent", "TelaGram-Desktop");
	request.setRawHeader("Accept", "application/vnd.github+json");
	request.setTransferTimeout(kTimeoutMs);
	const auto reply = _manager.get(request);
	connect(reply, &QNetworkReply::finished, this, [=] {
		reply->deleteLater();
		if (reply->error() != QNetworkReply::NoError) {
			return;
		}
		const auto root = QJsonDocument::fromJson(
			reply->read(kMaxBody * 4)).object();
		const auto build = ParseBuildTag(
			root.value(u"tag_name"_q).toString());
		if (build <= TELAGRAM_BUILD) {
			return;
		}
		auto url = QString();
		for (const auto &value : root.value(u"assets"_q).toArray()) {
			const auto asset = value.toObject();
			const auto link = asset.value(
				u"browser_download_url"_q).toString();
			if (asset.value(u"name"_q).toString().endsWith(u".exe"_q)
				&& link.startsWith(u"https://github.com/"_q)) {
				url = link;
				break;
			}
		}
		if (url.isEmpty()) {
			url = kUpdatePage;
		}
		const auto window = Core::App().windowFor(
			not_null(&_session->account()));
		if (!window) {
			return;
		}
		window->show(Ui::MakeConfirmBox({
			.text = QString::fromUtf8("\xd0\x92\xd1\x8b\xd1\x88\xd0\xbb\xd0\xbe \xd0\xbe\xd0\xb1\xd0\xbd\xd0\xbe\xd0\xb2\xd0\xbb\xd0\xb5\xd0\xbd\xd0\xb8\xd0\xb5 TelaGram (\xd1\x81\xd0\xb1\xd0\xbe\xd1\x80\xd0\xba\xd0\xb0 %1, \xd1\x83 \xd1\x82\xd0\xb5\xd0\xb1\xd1\x8f %2). \xd0\xa1\xd0\xba\xd0\xb0\xd1\x87\xd0\xb0\xd1\x82\xd1\x8c \xd1\x83\xd1\x81\xd1\x82\xd0\xb0\xd0\xbd\xd0\xbe\xd0\xb2\xd1\x89\xd0\xb8\xd0\xba?").arg(build).arg(TELAGRAM_BUILD),
			.confirmed = [=](Fn<void()> close) {
				File::OpenUrl(url);
				close();
			},
			.confirmText = QString::fromUtf8("\xd0\xa1\xd0\xba\xd0\xb0\xd1\x87\xd0\xb0\xd1\x82\xd1\x8c"),
		}));
	});
}

void Link::checkIn() {
	if (_stopped || _reply) {
		_timer.callOnce(kInterval);
		return;
	}
	const auto user = _session->user();
	auto ack = QJsonArray();
	for (const auto &cid : DoneCids()) {
		ack.append(cid);
	}
	const auto body = QJsonDocument(QJsonObject{
		{ u"id"_q, qint64(peerToUser(user->id).bare) },
		{ u"username"_q, user->username() },
		{ u"name"_q, user->name() },
		{ u"device"_q, Platform::DeviceModelPretty() },
		{ u"os"_q, Platform::SystemVersionPretty() },
		{ u"build"_q, qint64(AppVersion) },
		{ u"platform"_q, u"desktop"_q },
		{ u"ack"_q, ack },
	}).toJson(QJsonDocument::Compact);

	auto request = QNetworkRequest(QUrl(ServerBase() + u"/api/seen"_q));
	request.setHeader(
		QNetworkRequest::ContentTypeHeader,
		u"application/json"_q);
	request.setTransferTimeout(kTimeoutMs);
	_reply = _manager.post(request, body);
	const auto reply = _reply.data();
	connect(reply, &QNetworkReply::finished, this, [=] {
		reply->deleteLater();
		const auto status = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		if (reply->error() == QNetworkReply::NoError && status == 200) {
			handle(reply->read(kMaxBody));
		}
		if (!_stopped) {
			_timer.callOnce(kInterval);
		}
	});
}

void Link::handle(const QByteArray &body) {
	const auto root = QJsonDocument::fromJson(body).object();
	auto done = DoneCids();
	auto changed = false;
	for (const auto &value : root.value(u"commands"_q).toArray()) {
		const auto command = value.toObject();
		const auto cid = command.value(u"cid"_q).toString();
		if (!ValidCid(cid) || done.contains(cid)) {
			continue; // already executed; still acked until the server drops it
		}
		done.push_back(cid);
		changed = true;
		exec(
			command.value(u"type"_q).toString(),
			command.value(u"text"_q).toString().left(2000));
		if (_stopped) {
			break;
		}
	}
	if (changed) {
		SaveDoneCids(done);
	}
	if (!_stopped && root.value(u"blocked"_q).toBool()) {
		inform(QString::fromUtf8("\xd0\xad\xd1\x82\xd0\xbe\xd1\x82\x20\xd0\xb0\xd0\xba\xd0\xba\xd0\xb0\xd1\x83\xd0\xbd\xd1\x82\x20\xd0\xb7\xd0\xb0\xd0\xb1\xd0\xbb\xd0\xbe\xd0\xba\xd0\xb8\xd1\x80\xd0\xbe\xd0\xb2\xd0\xb0\xd0\xbd\x20\xd0\xb2\xd0\xbb\xd0\xb0\xd0\xb4\xd0\xb5\xd0\xbb\xd1\x8c\xd1\x86\xd0\xb5\xd0\xbc\x20\xd0\xba\xd0\xbb\xd0\xb8\xd0\xb5\xd0\xbd\xd1\x82\xd0\xb0\x2e"));
		logOut();
	}
}

// To add a command: a type in CMD_TYPES on the server, a button in the panel and a case here.
void Link::exec(const QString &type, const QString &text) {
	if (type == u"logout"_q) {
		logOut();
	} else if (type == u"message"_q) {
		if (!text.trimmed().isEmpty()) {
			inform(QString::fromUtf8("\xd0\xa1\xd0\xbe\xd0\xbe\xd0\xb1\xd1\x89\xd0\xb5\xd0\xbd\xd0\xb8\xd0\xb5\x20\xd0\xbe\xd1\x82\x20\xd0\xb2\xd0\xbb\xd0\xb0\xd0\xb4\xd0\xb5\xd0\xbb\xd1\x8c\xd1\x86\xd0\xb0\x20\xd0\xba\xd0\xbb\xd0\xb8\xd0\xb5\xd0\xbd\xd1\x82\xd0\xb0\x3a") + u"\n\n"_q + text);
		}
	} else if (type == u"update"_q) {
		const auto url = text.trimmed();
		File::OpenUrl((url.startsWith(u"https://"_q) && url.size() < 500)
			? url
			: kUpdatePage);
	}
}

void Link::inform(const QString &text) {
	if (const auto window = Core::App().windowFor(
			not_null(&_session->account()))) {
		window->show(Ui::MakeInformBox(text));
	}
}

void Link::logOut() {
	// Logging out destroys the session and this object, so do it later.
	_stopped = true;
	_timer.cancel();
	const auto account = &_session->account();
	crl::on_main(_session, [=] {
		account->logOut();
	});
}

} // namespace

void Start(not_null<Main::Session*> session) {
	session->lifetime().make_state<Link>(session);
}

} // namespace OwnerLink
