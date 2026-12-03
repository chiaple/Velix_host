#include "ai/aiconfig.h"
#include "ai/secretstore.h"

#include <QCoreApplication>
#include <QObject>
#include <QSettings>

namespace Ai {

QList<ProviderPreset> Config::presets()
{
    return {
        {QStringLiteral("deepseek"), QStringLiteral("DeepSeek"), ApiFormat::OpenAi,
         QStringLiteral("https://api.deepseek.com/v1"), QStringLiteral("deepseek-chat"), false},
        {QStringLiteral("openai"), QStringLiteral("OpenAI"), ApiFormat::OpenAi,
         QStringLiteral("https://api.openai.com/v1"), QStringLiteral("gpt-4o-mini"), false},
        {QStringLiteral("qwen"), QObject::tr("通义千问 (DashScope)"), ApiFormat::OpenAi,
         QStringLiteral("https://dashscope.aliyuncs.com/compatible-mode/v1"), QStringLiteral("qwen-plus"), false},
        {QStringLiteral("zhipu"), QObject::tr("智谱 GLM"), ApiFormat::OpenAi,
         QStringLiteral("https://open.bigmodel.cn/api/paas/v4"), QStringLiteral("glm-4-flash"), false},
        {QStringLiteral("siliconflow"), QObject::tr("硅基流动 (SiliconFlow)"), ApiFormat::OpenAi,
         QStringLiteral("https://api.siliconflow.cn/v1"), QStringLiteral("Qwen/Qwen2.5-72B-Instruct"), false},
        {QStringLiteral("anthropic"), QStringLiteral("Anthropic (Claude)"), ApiFormat::Anthropic,
         QStringLiteral("https://api.anthropic.com"), QStringLiteral("claude-opus-5-5"), false},
        {QStringLiteral("ollama"), QObject::tr("本地 Ollama"), ApiFormat::OpenAi,
         QStringLiteral("http://127.0.0.1:11434/v1"), QStringLiteral("qwen2.5:7b"), true},
        {QStringLiteral("custom"), QObject::tr("自定义兼容接口"), ApiFormat::OpenAi,
         QString(), QString(), false},
    };
}

ProviderPreset Config::presetById(const QString &id)
{
    for (const ProviderPreset &p : presets()) {
        if (p.id == id)
            return p;
    }
    return presets().first();
}

Config Config::load(bool includeKey)
{
    QSettings settings;
    Config cfg;
    cfg.providerId = settings.value(QStringLiteral("ai/provider"), cfg.providerId).toString();
    const QString fmt = settings.value(QStringLiteral("ai/format"), QStringLiteral("openai")).toString();
    cfg.format = fmt == QLatin1String("anthropic") ? ApiFormat::Anthropic : ApiFormat::OpenAi;
    cfg.baseUrl = settings.value(QStringLiteral("ai/baseUrl"), cfg.baseUrl).toString().trimmed();

    const QString name = apiKeySecretName();
    const QString settingsKey = settings.value(QStringLiteral("ai/apiKey")).toString().trimmed();
    cfg.keyLoaded = includeKey;
    if (!includeKey) {
        cfg.hasKey = !settingsKey.isEmpty() || SecretStore::exists(name);
    } else if (SecretStore::preferred()) {
        // Windows：凭据管理器里没有、设置里有(旧版本存的)：搬进凭据管理器，成功就删掉设置里的明文
        if (SecretStore::read(name, &cfg.apiKey)) {
            cfg.apiKey = cfg.apiKey.trimmed();
        } else {
            cfg.apiKey = settingsKey;
            if (!settingsKey.isEmpty() && SecretStore::write(name, settingsKey))
                settings.remove(QStringLiteral("ai/apiKey"));
        }
    } else {
        cfg.apiKey = settingsKey;
        // macOS：上一版存进钥匙串的 Key 搬回设置文件(读的时候系统最后弹一次窗)，然后删掉钥匙串里的记录
        QString legacy;
        if (settingsKey.isEmpty() && SecretStore::exists(name) && SecretStore::read(name, &legacy)) {
            cfg.apiKey = legacy.trimmed();
            settings.setValue(QStringLiteral("ai/apiKey"), cfg.apiKey);
            SecretStore::remove(name);
        }
    }
    if (includeKey)
        cfg.hasKey = !cfg.apiKey.isEmpty();
    cfg.model = settings.value(QStringLiteral("ai/model"), cfg.model).toString().trimmed();
    cfg.extraSystemPrompt = settings.value(QStringLiteral("ai/extraSystemPrompt")).toString();
    cfg.maxTokens = qBound(256, settings.value(QStringLiteral("ai/maxTokens"), cfg.maxTokens).toInt(), 32768);
    cfg.temperature = qBound(0.0, settings.value(QStringLiteral("ai/temperature"), cfg.temperature).toDouble(), 2.0);
    return cfg;
}

namespace {

// 保存 API Key：Windows 存进凭据管理器(成功就删掉设置里的明文)，其他系统存在本机设置里；空的就两处都删
void saveKey(const QString &key)
{
    QSettings settings;
    const QString name = Config::apiKeySecretName();
    if (SecretStore::preferred()) {
        const bool stored = key.isEmpty() ? SecretStore::remove(name) : SecretStore::write(name, key);
        if (stored) {
            settings.remove(QStringLiteral("ai/apiKey"));
            return;
        }
    }
    if (key.isEmpty())
        settings.remove(QStringLiteral("ai/apiKey"));
    else
        settings.setValue(QStringLiteral("ai/apiKey"), key);
}

} // namespace

void Config::save() const
{
    QSettings settings;
    settings.setValue(QStringLiteral("ai/provider"), providerId);
    settings.setValue(QStringLiteral("ai/format"),
                      format == ApiFormat::Anthropic ? QStringLiteral("anthropic") : QStringLiteral("openai"));
    settings.setValue(QStringLiteral("ai/baseUrl"), baseUrl.trimmed());
    if (keyLoaded)
        saveKey(apiKey.trimmed());  // load(false) 载入的配置没读 Key：只存其他设置，Key 原样不动
    settings.setValue(QStringLiteral("ai/model"), model.trimmed());
    settings.setValue(QStringLiteral("ai/extraSystemPrompt"), extraSystemPrompt);
    settings.setValue(QStringLiteral("ai/maxTokens"), maxTokens);
    settings.setValue(QStringLiteral("ai/temperature"), temperature);
}

QString Config::apiKeySecretName()
{
    return QStringLiteral("%1/%2/ai-api-key")
        .arg(QCoreApplication::organizationName(), QCoreApplication::applicationName());
}

bool Config::isReady(QString *reason) const
{
    if (baseUrl.trimmed().isEmpty()) {
        if (reason) *reason = QObject::tr("请先在「设置 → AI 助手」中填写接口地址 (Base URL)");
        return false;
    }
    const QUrl url = endpointUrl();
    if (!url.isValid() || (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))) {
        if (reason) *reason = QObject::tr("接口地址格式不正确，请以 http:// 或 https:// 开头");
        return false;
    }
    if (model.trimmed().isEmpty()) {
        if (reason) *reason = QObject::tr("请先在「设置 → AI 助手」中填写模型名称");
        return false;
    }
    const bool keyOptional = presetById(providerId).keyOptional
                             || url.host() == QLatin1String("127.0.0.1")
                             || url.host() == QLatin1String("localhost");
    const bool missingKey = keyLoaded ? apiKey.trimmed().isEmpty()
                                      : (apiKey.trimmed().isEmpty() && !hasKey);
    if (!keyOptional && missingKey) {
        if (reason) *reason = QObject::tr("请先在「设置 → AI 助手」中填写 API Key");
        return false;
    }
    return true;
}

QUrl Config::endpointUrl() const
{
    QString url = baseUrl.trimmed();
    while (url.endsWith(QLatin1Char('/')))
        url.chop(1);
    if (url.isEmpty())
        return {};
    if (format == ApiFormat::Anthropic) {
        if (url.endsWith(QLatin1String("/v1/messages")))
            return QUrl(url);
        if (url.endsWith(QLatin1String("/v1")))
            return QUrl(url + QStringLiteral("/messages"));
        return QUrl(url + QStringLiteral("/v1/messages"));
    }
    if (url.endsWith(QLatin1String("/chat/completions")))
        return QUrl(url);
    return QUrl(url + QStringLiteral("/chat/completions"));
}

} // namespace Ai
