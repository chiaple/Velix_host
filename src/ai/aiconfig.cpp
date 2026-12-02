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

Config Config::load()
{
    QSettings settings;
    Config cfg;
    cfg.providerId = settings.value(QStringLiteral("ai/provider"), cfg.providerId).toString();
    const QString fmt = settings.value(QStringLiteral("ai/format"), QStringLiteral("openai")).toString();
    cfg.format = fmt == QLatin1String("anthropic") ? ApiFormat::Anthropic : ApiFormat::OpenAi;
    cfg.baseUrl = settings.value(QStringLiteral("ai/baseUrl"), cfg.baseUrl).toString().trimmed();
    const QString legacyKey = settings.value(QStringLiteral("ai/apiKey")).toString().trimmed();
    if (SecretStore::available() && SecretStore::read(apiKeySecretName(), &cfg.apiKey)) {
        cfg.apiKey = cfg.apiKey.trimmed();
    } else {
        cfg.apiKey = legacyKey;
        // 旧版本明文存在设置里的 Key：搬进系统凭据库，搬成功就从设置里删掉
        if (!legacyKey.isEmpty() && SecretStore::available()
            && SecretStore::write(apiKeySecretName(), legacyKey))
            settings.remove(QStringLiteral("ai/apiKey"));
    }
    cfg.model = settings.value(QStringLiteral("ai/model"), cfg.model).toString().trimmed();
    cfg.extraSystemPrompt = settings.value(QStringLiteral("ai/extraSystemPrompt")).toString();
    cfg.maxTokens = qBound(256, settings.value(QStringLiteral("ai/maxTokens"), cfg.maxTokens).toInt(), 32768);
    cfg.temperature = qBound(0.0, settings.value(QStringLiteral("ai/temperature"), cfg.temperature).toDouble(), 2.0);
    return cfg;
}

void Config::save() const
{
    QSettings settings;
    settings.setValue(QStringLiteral("ai/provider"), providerId);
    settings.setValue(QStringLiteral("ai/format"),
                      format == ApiFormat::Anthropic ? QStringLiteral("anthropic") : QStringLiteral("openai"));
    settings.setValue(QStringLiteral("ai/baseUrl"), baseUrl.trimmed());
    const QString key = apiKey.trimmed();
    bool stored = false;
    if (SecretStore::available()) {
        stored = key.isEmpty() ? SecretStore::remove(apiKeySecretName())
                               : SecretStore::write(apiKeySecretName(), key);
    }
    if (stored)
        settings.remove(QStringLiteral("ai/apiKey"));  // 存进凭据库了：设置里不留明文
    else if (key.isEmpty())
        settings.remove(QStringLiteral("ai/apiKey"));
    else
        settings.setValue(QStringLiteral("ai/apiKey"), key);  // 没有凭据库(或写入失败)：退回存在本机设置里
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
    if (!keyOptional && apiKey.trimmed().isEmpty()) {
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
