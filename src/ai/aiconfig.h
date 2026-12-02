#pragma once

#include <QList>
#include <QString>
#include <QUrl>

namespace Ai {

enum class ApiFormat {
    OpenAi,     // OpenAI 兼容接口（/chat/completions）：OpenAI、DeepSeek、通义千问、智谱、硅基流动、Ollama 等
    Anthropic,  // Anthropic 原生接口（/v1/messages）：Claude
};

struct ProviderPreset
{
    QString id;
    QString name;
    ApiFormat format = ApiFormat::OpenAi;
    QString baseUrl;
    QString defaultModel;
    bool keyOptional = false;  // 本地 Ollama 等可不填 API Key
};

// AI 助手接入配置（仅存本机，不随方案 / 配置导出）。API Key 在 Windows 上存进凭据管理器，
// 其他系统存在本机设置文件里(只有当前用户能读)；其余设置都存在本机设置(QSettings)里
struct Config
{
    QString providerId = QStringLiteral("deepseek");
    ApiFormat format = ApiFormat::OpenAi;
    QString baseUrl = QStringLiteral("https://api.deepseek.com/v1");
    QString apiKey;
    QString model = QStringLiteral("deepseek-chat");
    QString extraSystemPrompt;
    int maxTokens = 4096;
    double temperature = 0.2;

    static QList<ProviderPreset> presets();
    static ProviderPreset presetById(const QString &id);

    // includeKey = false：不读 API Key 本身，只记下有没有(hasKey)。启动、刷新状态时用，
    // 真正发请求、打开设置页时再读 Key(旧版本存在 macOS 钥匙串里的 Key 读的时候系统会弹窗)
    static Config load(bool includeKey = true);
    bool hasKey = false;     // 有没有 API Key(apiKey 可能没读出来)
    bool keyLoaded = true;   // apiKey 是不是读出来的值；load(false) 为 false，这时 save() 不动 Key
    void save() const;

    // API Key 在系统凭据库里的条目名：带上程序的组织名和程序名，测试程序不会覆盖正式程序的 Key
    static QString apiKeySecretName();

    bool isReady(QString *reason = nullptr) const;
    QUrl endpointUrl() const;
};

} // namespace Ai
