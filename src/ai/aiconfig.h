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

// AI 助手接入配置（仅存本机，不随方案 / 配置导出）。API Key 存进系统凭据库(Windows 凭据管理器、
// macOS 钥匙串)，没有凭据库的系统(Linux)存在本机设置里；其余设置存在本机设置(QSettings)里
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

    static Config load();
    void save() const;

    // API Key 在系统凭据库里的条目名：带上程序的组织名和程序名，测试程序不会覆盖正式程序的 Key
    static QString apiKeySecretName();

    bool isReady(QString *reason = nullptr) const;
    QUrl endpointUrl() const;
};

} // namespace Ai
